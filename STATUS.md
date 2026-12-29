# STATUS — the gate registry, generated

<!-- GENERATED FILE — do not edit by hand.
     `tools/status_md.py` rewrites it from the files CMake writes at
     configure time (pom68k_gates.tsv, pom68k_gates_absent.tsv,
     pom68k_gate_manifest.tsv); `docs_test` fails when this file and the
     configured registry disagree. -->

The default registry has more than one size: the native-backend locksteps
register only on the host they exercise. Its union below is derivable
identically on every host (the absent roster is added back); each *Registered
on* section is owned by the host it names and regenerated there — the same
division of labour as `gate_resource_budgets.tsv`. `PRODUCT_LLE` is a distinct,
opt-in configuration: its section records both the shared gates it qualifies
and the gates it alone registers. Recorded runs name their configuration and
carry `tools/gate_execution_census.py`'s executed/soft-skipped pair: quote the
pair, never the green total alone — a soft-skipped gate exited 0 and proved
nothing about the behaviour it names.

## Union across hosts — 753 gates

| `ctest -L` | selects |
|---|---|
| `cpu-vectors` | 8 |
| `etalon` | 377 |
| `etalon-core` | 16 |
| `gui` | 3 |
| `interp-only` | 9 |
| `jit` | 153 |
| `jit-fast` | 8 |
| `m030` | 222 |
| `m040` | 114 |
| `smoke` | 9 |
| `unit` | 327 |
| `wasm` | 46 |

`-L` is a regex over each label: `jit` also selects `jit-fast`, `etalon`
also selects `etalon-core`. The asset/host/scope/tier dimensions and the
scheduling slots are per-host manifest facts and live in the sections below.

## Registered on aarch64

726 gates registered; 27 union gates cannot register here: `cache040_test`, `callm_rtm_test`, `jit_asset_free_lockstep_test`, `jit_backend_parity_test`, `jit_copyback_bsr_040_test`, `jit_copyback_pair_040_control_test`, `jit_copyback_pair_040_test`, `jit_copyback_write_040_control_test`, `jit_copyback_write_040_test`, `jit_lockstep_030_a64_alignment_test`, `jit_lockstep_030_a64_experimental_test`, `jit_lockstep_030_x64_alignment_test`, `jit_lockstep_030_x64_experimental_test`, `jit_lockstep_030_x64_packed_ccr_test`, `jit_lockstep_a64_coarse_test`, `jit_lockstep_x64_fine_test`, `jit_lockstep_x64_test`, `jit_program_fuzz_040_dcache_cacr_test`, `jit_program_fuzz_040_dcache_replay_test`, `jit_program_fuzz_040_dcache_test`, `jit_program_fuzz_040_ext2_test`, `jit_program_fuzz_040_mmu_dcache_test`, `jit_program_fuzz_040_mmutt_test`, `jit_restart_write_030_test`, `jit_store_guard_a64_test`, `mmu040_atc_test`, `moira_interp_callm_rtm_test`.

| dimension | value | gates |
|---|---|---|
| assets | none | 226 |
| assets | optional | 39 |
| assets | required | 461 |
| host | any | 700 |
| host | native | 26 |
| scope | component | 189 |
| scope | engine | 110 |
| scope | profile | 423 |
| scope | repository | 4 |
| tier | daily | 226 |
| tier | full | 484 |
| tier | platform | 16 |
| slots_src | assumed | 611 |
| slots_src | measured | 115 |

Scheduling cost if every gate ran at once: 954 slots of 256 MiB (`slots_src` says which rows are measured — an `assumed` gate is scheduled as one slot because nobody has measured it here).

## Registered on x86_64

700 gates registered; 53 union gates cannot register here: `cache040_test`, `callm_rtm_test`, `jit_asset_free_lockstep_test`, `jit_backend_parity_test`, `jit_copyback_bsr_040_test`, `jit_copyback_pair_040_control_test`, `jit_copyback_pair_040_test`, `jit_copyback_write_040_control_test`, `jit_copyback_write_040_test`, `jit_lockstep_030_a64_alignment_test`, `jit_lockstep_030_a64_experimental_test`, `jit_lockstep_030_native030_test`, `jit_lockstep_030_x64_alignment_test`, `jit_lockstep_030_x64_experimental_test`, `jit_lockstep_030_x64_packed_ccr_test`, `jit_lockstep_a64_coarse_test`, `jit_lockstep_board_duo230_native030_test`, `jit_lockstep_board_duo280_native040_test`, `jit_lockstep_board_iici_native030_test`, `jit_lockstep_board_iifx_native030_test`, `jit_lockstep_board_iivx_native030_test`, `jit_lockstep_board_lc3_native030_test`, `jit_lockstep_board_pb170_native030_test`, `jit_lockstep_board_pb180_native030_test`, `jit_lockstep_board_q700_native040_test`, `jit_lockstep_board_se30_native030_test`, `jit_lockstep_native040_test`, `jit_lockstep_x64_fine_test`, `jit_lockstep_x64_test`, `jit_program_fuzz_030_native030_debt_test`, `jit_program_fuzz_030_native030_mmu_test`, `jit_program_fuzz_030_native030_modes_test`, `jit_program_fuzz_030_native030_smc_test`, `jit_program_fuzz_030_native030_test`, `jit_program_fuzz_030_native030_tinybuf_test`, `jit_program_fuzz_040_dcache_cacr_test`, `jit_program_fuzz_040_dcache_replay_test`, `jit_program_fuzz_040_dcache_test`, `jit_program_fuzz_040_ext2_test`, `jit_program_fuzz_040_mmu_dcache_test`, `jit_program_fuzz_040_mmutt_test`, `jit_program_fuzz_040_native040_debt_test`, `jit_program_fuzz_040_native040_fullext_test`, `jit_program_fuzz_040_native040_modes_test`, `jit_program_fuzz_040_native040_smc_test`, `jit_program_fuzz_040_native040_splitpage_test`, `jit_program_fuzz_040_native040_test`, `jit_program_fuzz_040_native040_tinybuf_test`, `jit_restart_write_030_test`, `jit_run030_test`, `jit_store_guard_a64_test`, `mmu040_atc_test`, `moira_interp_callm_rtm_test`.

| dimension | value | gates |
|---|---|---|
| assets | none | 212 |
| assets | optional | 39 |
| assets | required | 449 |
| host | any | 700 |
| scope | component | 189 |
| scope | engine | 84 |
| scope | profile | 423 |
| scope | repository | 4 |
| tier | daily | 212 |
| tier | full | 472 |
| tier | platform | 16 |
| slots_src | assumed | 594 |
| slots_src | measured | 106 |

Scheduling cost if every gate ran at once: 1054 slots of 256 MiB (`slots_src` says which rows are measured — an `assumed` gate is scheduled as one slot because nobody has measured it here).

## PRODUCT_LLE on aarch64

Configuration union across hosts: 287 gates.

| `ctest -L` | selects |
|---|---|
| `a64` | 21 |
| `a64-oracle` | 18 |
| `etalon` | 154 |
| `etalon-core` | 12 |
| `gui` | 1 |
| `jit` | 44 |
| `jit-fast` | 8 |
| `lle` | 18 |
| `m030` | 68 |
| `m040` | 70 |
| `product` | 18 |
| `smoke` | 9 |
| `unit` | 132 |

282 gates registered; 5 union gates cannot register here: `jit_lockstep_030_x64_alignment_test`, `jit_lockstep_030_x64_experimental_test`, `jit_lockstep_030_x64_packed_ccr_test`, `jit_lockstep_x64_fine_test`, `jit_lockstep_x64_test`.

| dimension | value | gates |
|---|---|---|
| assets | none | 102 |
| assets | optional | 15 |
| assets | required | 165 |
| host | a64 | 12 |
| host | any | 264 |
| host | native | 6 |
| scope | component | 104 |
| scope | engine | 21 |
| scope | profile | 154 |
| scope | repository | 3 |
| tier | daily | 102 |
| tier | full | 168 |
| tier | platform | 12 |
| config | all | 274 |
| config | product-lle | 8 |
| slots_src | assumed | 166 |
| slots_src | measured | 116 |

Scheduling cost if every gate ran at once: 509 slots of 256 MiB (`slots_src` says which rows are measured — an `assumed` gate is scheduled as one slot because nobody has measured it here).

## Recorded runs

Appended by `tools/status_md.py --record-run [--log FILE] [--note TEXT]`.
Copy `LastTest.log` the moment a run ends: every ctest invocation
overwrites it, including a one-gate `ctest -R`.

| start | host | configuration | in log | executed | soft-skipped | failed | note |
|---|---|---|---|---|---|---|---|
| Aug 29 23:58 +04 | x86_64 | default | 235 | 232 | 1 | 2 | first FULL registry run on an x86-64 host carrying the assets; ctest -j64, 3134 s wall; the two reds land on dirty/drifted reference volumes (check_volume_state.py) |
| Aug 30 01:24 +04 | x86_64 | default | 235 | 231 | 1 | 3 | stability repeat, ctest -j64, 3271 s wall; same two fixture reds, plus iivx_persist_etalon Timeout at 1800 s after passing run 1 at 1795.94 s — a gate sitting ON its bound here |
| Sep 01 22:49 +04 | x86_64 | default | 236 | 235 | 1 | 0 | first ALL-GREEN full registry run on the x86-64 proof host: 236/236 in 3313 s, ctest -j64; census 235 executed / 1 expected soft-skip (jit_store_guard_a64); clean hdv/ref fixtures, iivx TIMEOUT 2700 |
| Sep 01 23:45 +04 | x86_64 | default | 236 | 235 | 1 | 0 | consecutive ALL-GREEN repeat on the same tree: 236/236 in 3316 s, ctest -j64, census identical (235/1/0) — milestone-1 exit criterion met for x86-64 |
| Sep 06 21:03 +04 | aarch64 | default | 56 | 56 | 0 | 0 | AArch64-native 68030 requalification: ctest -L m030 serial, 56/56 in 2970.62 s; census 56 executed / 0 soft-skipped / 0 failed after assets.lock strict 38/38. jit_store_guard_a64_test also passed separately, 1/1 in 0.89 s. |
| Sep 09 23:30 +04 | aarch64 | default | 92 | 92 | 0 | 0 | AppleShare persistence: full rebuild, asset-none outside sandbox |
| Sep 09 23:31 +04 | aarch64 | default | 1 | 1 | 0 | 0 | AppleShare: real Mac OS 8.1 two-fork transfers before and after reconnect |
| Sep 10 07:10 +04 | aarch64 | default | 92 | 92 | 0 | 0 | AppleShare outage session fixes: full rebuild, asset-none, 92 executed, zero skips |
| Sep 10 07:41 +04 | aarch64 | default | 1 | 1 | 0 | 0 | Data-fork outage: real Mac OS 8.1 reconnects on a fresh SLS and retries both forks, 196.44 s, executed |
| Sep 10 07:52 +04 | aarch64 | default | 92 | 92 | 0 | 0 | Full rebuild after AFP listener rotation and socket-scoped ATP cache: asset-none 92 executed, zero skips |
| Sep 10 07:52 +04 | aarch64 | default | 3 | 3 | 0 | 0 | Real Mac OS 8.1: clean reconnect plus data/resource outages, exact two-fork retries and Finder partial-copy cleanup; 3 executed, zero skips, 546.48 s |
| Sep 10 08:01 +04 | aarch64 | default | 92 | 92 | 0 | 0 | Final AppleShare outage regression: 92 asset-none gates executed, zero skips, 9.29 s |
| Sep 10 17:29 +04 | aarch64 | default | 92 | 92 | 0 | 0 | Ethernet independent of AppleTalk: full rebuild, 92 asset-none executed, zero skips |
| Sep 10 17:32 +04 | aarch64 | default | 1 | 1 | 0 | 0 | Ethernet separation: real Mac OS 8.1 AppleShare clean reconnect and exact two-fork copies unchanged; 141.04 s, executed |
| Sep 10 21:09 +04 | aarch64 | default | 1 | 1 | 0 | 0 | Real DaynaPORT SCSI/Link driver: Dayna's installer, EtherTalk over the card, MacTCP 192.168.151.2 and an answered injected echo, 156.92 s, executed |
| Sep 10 21:17 +04 | aarch64 | default | 92 | 92 | 0 | 0 | Asset-free tier after the real-driver gate landed: 92 executed, zero skips |
| Sep 10 22:25 +04 | aarch64 | default | 1 | 1 | 0 | 0 | Wire latency on the Ethernet segment: MacTCP Ping reports 5/5 success over the real DaynaPORT driver, 154.10 s, executed |
| Sep 10 23:58 +04 | aarch64 | default | 93 | 93 | 0 | 0 | EtherTalk bridge: 93 asset-none gates executed, zero skips |
| Sep 11 00:02 +04 | aarch64 | default | 1 | 1 | 0 | 0 | Real DaynaPORT driver end to end: install, EtherTalk on the card, the guest joins net 2 and its Chooser lists POM68K, MacTCP 5/5 pings |
| Sep 11 00:51 +04 | aarch64 | default | 1 | 1 | 0 | 0 | AppleShare over EtherTalk: the guest mounts the volume on the card and its new folder lands on the host |
| Sep 11 07:09 +04 | aarch64 | default | 2 | 2 | 0 | 0 | EtherTalk vs LocalTalk transfer rate: the same two-fork duplicate, 2.20 s of guest time on the card against 165-241 s on the SCC |
| Sep 11 13:56 +04 | x86_64 | default | 3 | 3 | 0 | 0 | x86-64 leg of the DaynaPort handoff: ethertalk_test and daynaport_test asset-free, docs_test against the x86_64 section regenerated from a real configure (263 registered, no diff to the hand refresh) |
| Sep 11 13:57 +04 | x86_64 | default | 2 | 2 | 0 | 0 | x86-64 leg of the DaynaPort handoff: Dayna's own driver end to end (install, EtherTalk on the card, MacTCP, AppleShare mounted and written over the card) in 528.52 s, its transfer 41984 bytes in 2.20 s of guest time as on AArch64; AFP live over LocalTalk 240.68 s identical, the second copy 171.67 s against AArch64's 165.17 |
| Sep 11 21:00 +04 | x86_64 | default | 92 | 91 | 0 | 1 | LocalTalk FCS-residue fix (Scc8530 lossless readiness) and the traced AFP gate: full rebuild, asset-none tier |
| Sep 11 21:12 +04 | x86_64 | default | 92 | 92 | 0 | 0 | asset-none rerun after regenerating CHANGELOG_INDEX.md: the previous row's one red was docs_test counting 489 of 490 dated entries, the new CHANGELOG entry not yet indexed |
| Sep 11 21:22 +04 | x86_64 | default | 6 | 6 | 0 | 0 | LocalTalk FCS-residue fix: the six network gates, outage variants closing every alert the guest has in front; every completed copy retransmit-free (4.15-4.65 s of guest time), EtherTalk 2.20 s unchanged |
| Sep 12 00:34 +04 | x86_64 | default | 263 | 261 | 1 | 1 | Phase 0 safety net on main 598428f after the 2026-09-11 SCC fix: full registry, ctest -j64, 2607 s wall; one red, lcii_floppy_etalon (no Cmd-N folder in the host file), deterministic alone and under the interpreter, so not contention and not the engine; lcii_floppy144_etalon soft-skips for its missing 1.44 MB image |
| Sep 12 02:21 +04 | x86_64 | default | 277 | 275 | 1 | 1 | full registry after the DaynaPort port to every SCSI platform; ctest -j64, a memcheck run co-resident on one core |
| Sep 12 10:14 +04 | x86_64 | default | 5 | 5 | 0 | 0 | the five asset-required save-state etalons after the v15 DaynaPort chunk: real ROMs, all executed, no skip — the format bump changes no existing result |
| Sep 12 12:38 +04 | x86_64 | default | 277 | 275 | 1 | 1 | full registry after serialising the three AFP timing gates (RUN_SERIAL): the data-outage variant is green in situ again, 0 client retransmissions on every copy; wall 3394 s against 2770 s, the cost of no longer overlapping them |
| Sep 12 16:08 +04 | x86_64 | default | 277 | 275 | 1 | 1 | full registry with the AFP server date pinned (AfpServer::setFixedDate) and RUN_SERIAL reverted: the three AFP gates pass while heavily contended, 0 retransmissions; wall 2752 s against 3394 s serialised and 2770 s before |
| Sep 13 01:18 +04 | x86_64 | default | 94 | 94 | 0 | 0 | asset-none after correcting four comments that denied the v15 DaynaPort chunk: 94 executed, 0 soft-skipped, 0 failed, 10.86 s, ctest -j16; comment-and-doc-only change, no gate changes result |
| Sep 13 11:33 +04 | x86_64 | default | 94 | 94 | 0 | 0 | asset-none after the 400K PWM spindle fix (Mac 128K/512K reach the Finder): 94 executed, 0 soft-skipped, 0 failed, 10.76 s, ctest -j16 |
| Sep 13 11:34 +04 | x86_64 | default | 28 | 26 | 1 | 1 | compact-family blast radius on real ROMs after the PWM fix: 26 executed, 1 soft-skipped (lcii_floppy144_etalon, no 1.44 MB image), 1 failed (lcii_floppy_etalon, red since 2026-09-12 with the same signature and structurally unreachable from this change: V8Memory has neither pwmPush nor hasPwmSpindle); 312 s, ctest -j8 |
| Sep 13 12:47 +04 | x86_64 | default | 94 | 94 | 0 | 0 | asset-none after registering mac128k_boot_etalon and mac512k_boot_etalon: registry regenerated to 279 here / 283 union, both new gates execute in 7.40 s apiece |
| Sep 13 15:30 +04 | x86_64 | default | 94 | 94 | 0 | 0 | asset-none after the DaynaPort GUI status line and cable toggle (S3+S4), rebuilt: EtherLink.cpp is in pom68k_core so every binary was stale |
| Sep 13 18:05 +04 | aarch64 | default | 95 | 95 | 0 | 0 | asset-none on the M4 (aarch64), DaynaPort staged card + NetworkWindow |
| Sep 13 18:29 +04 | aarch64 | default | 96 | 96 | 0 | 0 | asset-none on the M4 (aarch64), editable network configuration + atalk_hub_test |
| Sep 14 18:54 +04 | aarch64 | default | 18 | 16 | 2 | 0 | the sixteen DaynaPort gates on the M4 (aarch64): daynaport_test, both controller tests, q605_dayna_driver_etalon and the twelve dayna_boot etalons all EXECUTED (16/18; the two 64 K boot etalons soft-skip here for want of disks35/System 1.1.dsk) |
| Sep 14 19:27 +04 | aarch64 | default | 1 | 1 | 0 | 0 | q605_dayna_driver_etalon with its new cable phase on the M4: 231 s, EXECUTED (cable out: 8 guest ICMP requests, 0 frames back; in: 6 frames back) |
| Sep 14 21:48 +04 | aarch64 | default | 32 | 32 | 0 | 0 | the 32 <profile>_agent_boot_etalon variants on the M4 (aarch64): the agent installed by the host, launched by the Finder, mounting a live disk — every 68030/68040 board, the Mac II and SE/30 on System 7.0, the Duo |
| Sep 15 08:08 +04 | aarch64 | default | 4 | 4 | 0 | 0 | the four compact agent variants (Plus, SE, SE FDHD, Classic) on System 7.0 HD.dsk, M4: all EXECUTED, the 68000 Plus polls and mounts |
| Sep 15 08:14 +04 | aarch64 | default | 2 | 2 | 0 | 0 | iix/iicx base boot gates after the real Toby ROM install, M4 |
| Sep 16 11:19 +04 | aarch64 | default | 332 | 329 | 3 | 0 | first ALL-GREEN full registry run on the AArch64 proof host (Apple M4): 332/332 in 3945.89 s wall, ctest -j6, at 41912d1, after assets.lock strict 44/44. Census CORRECTED the same day: sst68000/sst68030/sst68040 had no corpus here and printed "soft skip" without the literal SKIP, so the tool counted them executed — 329 executed / 3 soft-skipped / 0 failed (CHANGELOG 2026-09-16 (eighth)); the corpus was then fetched from the TEST drive and the three gates executed, see the next row |
| Sep 16 14:50 +04 | aarch64 | default | 3 | 3 | 0 | 0 | the three SST corpus gates on the M4 after the corpus arrived from the TEST drive (pom68k-prive-20260906/depot-ignore/tests/data): sst68000 1 000 058/1 000 058 vectors across 124 files, sst68030 and sst68040 green; completes the 2026-09-16 11:19 run's census to every registered gate executed on AArch64 |
| Sep 16 21:31 +04 | aarch64 | default | 14 | 14 | 0 | 0 | the day's attributions on the M4: finder_boot_matrix macii × 7.5.5 six runs PASS (real and synthetic Toby); q605_afp_live_etalon seven runs PASS under POM68K_AFP_DATE (pinned, moving ×3, host, host±3600); q605_dayna_driver_etalon red at 400 s under the -j8 network sweep (node joined EtherTalk, 0 AppleShare sessions), green alone in 234 s |
| Oct 08 17:49 +04 | aarch64 | default | 15 | 15 | 0 | 0 | DART stored/RLE/LZH, physical tags, states and Plus System 3.3 internal/external DART boot |
| Oct 08 17:52 +04 | aarch64 | default | 15 | 15 | 0 | 0 | Final DART validation: RLE length 20960 is words, all 15 checks executed, Plus internal/external Finder |
| Oct 08 18:20 +04 | aarch64 | default | 26 | 26 | 0 | 0 | 512Ke/II FDHD hardware: 26 selected gates; original ROM/media Finder and input; GLUE sibling boots, physical MFM index and MMIO write, deterministic snapshots |
| Oct 08 18:23 +04 | aarch64 | default | 5 | 5 | 0 | 0 | Pinned-screen verification after new 512Ke/II FDHD keys: three original-ROM boots plus documentation and file-size budgets; 5/5 executed |
| Oct 08 18:52 +04 | aarch64 | default | 37 | 37 | 0 | 0 | Native MOOF: 37/37 gates executed; bit/flux codec, complete 160-track state, native export boot, Plus both bays, FDHD HD MOOF/ADB, existing floppy/profile and all snapshot families; zero soft skips |
| Oct 08 19:00 +04 | aarch64 | default | 13 | 13 | 0 | 0 | 13/13 after malformed-turn/spindle arithmetic bounds: native codec/full-media state, all snapshot families, five actual MOOF consumers, docs and budgets; zero skips |
| Oct 08 19:04 +04 | aarch64 | default | 4 | 4 | 0 | 0 | 4/4 final exporter provenance/META regression, production re-export real Plus boot, documentation and file-size budgets; zero skips |
| Oct 08 19:14 +04 | aarch64 | default | 20 | 20 | 0 | 0 | Weak read-amplifier output: 20 executed gates, zero skips; native GCR/MFM boots, IWM/SWIM and five state families. |
| Oct 08 19:16 +04 | aarch64 | default | 4 | 4 | 0 | 0 | Final weak-channel cases: stopped motor, exact GCR/HD MFM spacing, fresh IWM replay/export isolation; 4 executed, zero skips. |
| Oct 08 19:42 +04 | aarch64 | default | 2 | 0 | 0 | 2 | Oids gate discovery: two engines reject the warp animation at the playable-scene assertion; frame budget corrected after screenshot review. |
| Oct 08 19:49 +04 | aarch64 | default | 2 | 0 | 0 | 2 | Oids counterfactual discovery: both engines correctly reject Up as thrust; actual capture uses Option. Fresh state replay already exact. |
| Oct 08 19:50 +04 | aarch64 | default | 2 | 2 | 0 | 0 | Original Oids bit/flux capture: interpreter and JIT execute Finder launch, galaxy loading, Option thrust versus equal-time neutral, and exact fresh-machine replay; zero skips. |
| Oct 08 19:54 +04 | aarch64 | default | 6 | 5 | 0 | 1 | Engine audit: interpreter passed; threaded JIT leg rejected by an overly narrow compiled-block assertion. Its actual fast path is code-window execution; gate now checks that path too. |
| Oct 08 19:56 +04 | aarch64 | default | 6 | 6 | 0 | 0 | Final Oids application/physical-media/docs/budget gates: 6 executed, zero skips; real interpreter/threaded-window execution, flight counterfactual, exact fresh-state replay. |
| Oct 08 21:09 +04 | aarch64 | default | 22 | 22 | 0 | 0 | IWM cell serializer v26: 22 regression gates, actual Plus/II FDHD MOOF boot and original Oids interp/threaded flight+fresh restore; zero skips |
| Oct 08 21:10 +04 | aarch64 | default | 4 | 4 | 0 | 0 | IWM v26 final head/unchanged-select/reset exact arcs; native partial-byte replay, docs and size budgets: 4 passed, zero skips |
| Oct 08 21:15 +04 | aarch64 | default | 7 | 5 | 0 | 2 | Address-mask initial regression: protocol passes; MacIP socket sandbox failure and Dayna guest navigation failure before gateway attachment |
| Oct 08 21:17 +04 | aarch64 | default | 1 | 0 | 0 | 1 | Dayna driver diagnostic repeat: fails opening Network after AppleTalk restart, before Ethernet gateway attachment |
| Oct 08 21:17 +04 | aarch64 | default | 8 | 8 | 0 | 0 | RFC 950 Ethernet wire service: 8 unit/bus/network/docs/budget gates passed outside socket sandbox; zero skips |
| Oct 08 21:20 +04 | aarch64 | default | 1 | 0 | 0 | 1 | Dayna navigation diagnostic: preserved failure before gateway attachment; screenshot identifies missed disk selection |
| Oct 08 21:26 +04 | aarch64 | default | 9 | 9 | 0 | 0 | RFC 950 mask service final: 9 gates passed outside socket sandbox; actual Q605 Dayna install/EtherTalk/AFP/MacTCP regression after settled ADB volume gesture; zero skips |
| Oct 08 21:33 +04 | aarch64 | default | 2 | 2 | 0 | 0 | Final changelog anchor/date-index correction: documentation and file-size budgets passed; no ceiling raised |
| Oct 08 22:14 +04 | aarch64 | default | 114 | 114 | 0 | 0 | RARP wire service: full rebuild, 114 asset-none gates executed, zero skips; ROM profile manifest and Oids diagnostic declaration repaired. |
| Oct 08 22:14 +04 | aarch64 | default | 1 | 1 | 0 | 0 | Real Dayna installer/MacTCP Server without guest IP entry: RARP assignment, five successful pings, incoming echo, cable recovery and EtherTalk AFP; 1 executed, zero skips. |
| Oct 08 22:19 +04 | aarch64 | default | 1 | 1 | 0 | 0 | Final real Dayna manual-configuration regression: executed in 280.43 s, no skip; Server mode measured separately at 245.31 s and 535152 KiB peak RSS. |
| Oct 08 22:28 +04 | aarch64 | default | 114 | 114 | 0 | 0 | Final RARP regression after persistent MAC reservations and measured gate budget: 114 executed, zero skips; full rebuild, docs and file-size budgets passed. |
| Oct 08 22:59 +04 | aarch64 | default | 1 | 1 | 0 | 0 | RARP guest regression after NetProbe/control-panel navigation changes; executed, no skips |
| Oct 08 22:54 +04 | aarch64 | default | 114 | 114 | 0 | 0 | Snow RARP/NetProbe increment: all 114 asset-none gates executed outside socket sandbox |
| Oct 08 23:04 +04 | aarch64 | default | 1 | 1 | 0 | 0 | Real Dayna/MacTCP manual-address regression after NetProbe/control-panel navigation changes; executed, no skips |
| Oct 08 23:09 +04 | aarch64 | default | 3 | 3 | 0 | 0 | Real MacTCP DNS-to-TCP after RARP: network gate plus docs/size; 3 executed, no skips |
| Oct 08 23:25 +04 | aarch64 | default | 3 | 1 | 0 | 2 | PCAP real MacTCP guest passed: 741 frames, zero observation loss; docs citation drift and size checks failed in same run, corrections tracked separately |
| Oct 08 23:32 +04 | aarch64 | default | 115 | 115 | 0 | 0 | PCAP increment: all asset-none gates execute outside socket sandbox after citation/size fixes; no skips |
| Oct 14 11:37 +04 | x86_64 | default | 44 | 43 | 1 | 0 | ctest -L wasm, first WebAssembly pin replay (Emscripten 5.0.4, node 22.23, threaded/interp floor), one ctest -R per gate under the shared host lock: 43 executed, every pin equal to the native row; 1 asset skip (System 6.0.8 floppy absent here, natively too); 9062 s summed test time |
| Oct 14 18:14 +04 | x86_64 | default | 31 | 28 | 3 | 0 | Duo 210/250 profiles: duo210/duo250 boot (BoxFlag 23/32, Finder, pin 92faf30f6e0f9293) and agent variants, every duo230 gate, savestate/catalogue/config/docs/file-size; the 3 wasm_duo* rows soft-skip without the Emscripten tree |
| Oct 19 21:23 +04 | x86_64 | default | 9 | 9 | 0 | 0 | PB180c native/interpreter/agent and PB160 native/interpreter; synthetic Pangola and shared PowerBook contracts; private assets present |
| Oct 19 21:29 +04 | x86_64 | default | 8 | 8 | 0 | 0 | Native-required jit-fast after Pangola product integration; all 8 executed |
| Oct 19 21:30 +04 | x86_64 | default | 3 | 3 | 0 | 0 | Text sessions preserve required PMU/video firmware; 55-profile storage matrix and file-size contracts; all 3 executed |
| Oct 19 22:04 +04 | x86_64 | default | 5 | 5 | 0 | 0 | PB165c native/interpreter pinned Finder, PMU input and state replay; Startup Items agent and live mount; PB180c regression and synthetic color profiles; all 5 executed |
| Oct 19 22:10 +04 | x86_64 | default | 8 | 8 | 0 | 0 | Native-required jit-fast after PB165c integration; all 8 executed |
| Oct 19 22:10 +04 | x86_64 | default | 3 | 3 | 0 | 0 | PB165c session configuration, 56-profile storage matrix and file-size contracts; all 3 executed |
| Oct 19 22:39 +04 | x86_64 | default | 13 | 13 | 0 | 0 | Portable/PB100 headless board, both engines and PMU regression |
| Oct 19 23:59 +04 | x86_64 | default | 22 | 22 | 0 | 0 | Portable/PB100 product: public states, battery and firmware, both engines, agent live mount, GUI contracts, sessions and storage; all 22 executed |
| Oct 20 10:54 +04 | x86_64 | default | 4 | 4 | 0 | 0 | Portable/PB100 Finder sleep and key wake on x86-64; interpreter and threaded, real ROM/PMU/System 7.1; exact asleep and wake replay |
| Oct 20 10:56 +04 | x86_64 | default | 11 | 11 | 0 | 0 | Portable/PB100 sleep: interpreter/threaded, idle CPU registers and SCSI bus, exact asleep/wake snapshots; PMU/board/product and repository contracts; 11 executed, zero soft-skips |
| Oct 20 11:46 +04 | x86_64 | default | 14 | 14 | 0 | 0 | PowerBook slot-E RGB: all five Niagra/Pangola profiles under default native and interpreter; exact cold-restore replay and pointer on RGB; four LCD-only regressions; 14 executed, zero soft-skips |
| Oct 20 11:54 +04 | x86_64 | default | 10 | 10 | 0 | 0 | PowerBook external RGB: headless monitor queue/session capture, controller and legacy snapshots, Jaws/Niagra/Pangola regressions and repository contracts; 10 executed, zero soft-skips |
| Nov 08 21:29 +04 | aarch64 | default | 6 | 6 | 0 | 0 | Moira v29: bare continuation gate and five existing save-state gates |
| Nov 08 21:26 +04 | aarch64 | default | 12 | 3 | 9 | 0 | Moira v29 ARM64: 000/030/040 corpora present; nine extended corpora absent |
| Nov 08 21:35 +04 | aarch64 | default | 140 | 140 | 0 | 0 | Moira v29: asset-none plus the two remaining prior ARM64 jit-fast\|m030 gates (LC II boot, IIfx persistence) |
| Nov 09 06:56 +04 | aarch64 | default | 138 | 138 | 0 | 0 | Manual citation audit and physical CINV/CPUSH: full rebuild; all asset-none gates executed. FC2 reproduction remains separate and expected-failing. |
| Nov 09 16:44 +04 | aarch64 | default | 139 | 139 | 0 | 0 | FC2-tagged 68040 ATCs: complete rebuild, permanent 44-sequence gate, all asset-none gates executed; PFLUSH/PTEST and geometry remain open. |
| Nov 09 16:46 +04 | aarch64 | default | 4 | 4 | 0 | 0 | FC2 correction: the three present CPU corpora and Quadra 605 boot executed; no extended-corpus replay claimed. |
| Nov 10 12:15 +04 | aarch64 | default | 8 | 8 | 0 | 0 | ASan+UBSan: public CPU vectors, SoftFloat primitives, 030/040 corpora and FPU/state contexts |
| Nov 10 12:17 +04 | aarch64 | default | 24 | 24 | 0 | 0 | Final normal build: 24 CPU/JIT/state/docs gates, public vectors and SoftFloat boundary regressions |
| Nov 10 20:50 +04 | aarch64 | default | 102 | 101 | 1 | 0 | m040 tier (Moira release cut, dead 040 i-cache overlay removed): 102/102 passed; one soft-skip (q605_serial_etalon, serprobe not built) then executed alone and passed with the probe built |
| Nov 10 22:38 +04 | aarch64 | default | 141 | 141 | 0 | 0 | m030 tier with the 68030 CACR read mask $3313 (upstream f7844ac, row 86): 141/141 executed, zero skips |
| Nov 14 13:46 +04 | x86_64 | default | 246 | 245 | 1 | 0 | Fresh-seed sweep fixes (68030 MOVE to (xxx).L last write, 6888x move-out frame operand, save-state v32): ctest -L 'm030\|m040' -j16, 246/246 in 5901.61 s; census 245 executed / 1 soft-skipped (lcii_floppy144_etalon, no 1.44 MB image) / 0 failed |
| Nov 14 13:40 +04 | x86_64 | default | 37 | 37 | 0 | 0 | Same change: jit_sst*, cpu_vectors*, savestate*, moira_* -j8, 37/37; census 37 executed / 0 soft-skipped |
| Nov 14 22:29 +04 | x86_64 | default | 246 | 245 | 1 | 0 | Sweeps 2-5 fixes (VENDOR rows 103-108): ctest -L 'm030\|m040' -j16, 246/246 in 5847.73 s |
| Nov 14 22:24 +04 | x86_64 | default | 51 | 51 | 0 | 0 | Same change: sst*, jit_sst*, cpu_vectors*, savestate*, moira_* -j8, 51/51; census 51 executed / 0 soft-skipped |
| Nov 16 20:41 +04 | aarch64 | default | 145 | 145 | 0 | 0 | m030: 145 executed, no soft-skip; original c7a5a44f linked profile binaries (before later inspection/FPU changes) |
| Nov 17 08:13 +04 | aarch64 | default | 159 | 159 | 0 | 0 | 7c7bcaf baseline before D12: complete rebuilt asset-none tier; 159 executed, no soft-skip, 433.12 s; authorized GUI/PTY/loopback access |
| Nov 20 19:24 +04 | x86_64 | default | 292 | 289 | 2 | 1 | rebase onto upstream Moira ce28239 (worktree, before commit): ctest -L 'unit\|jit\|cpu-vectors' -j12, 291/292 in 1172 s; the red is jit_program_fuzz_030_sys_test Timeout at 300 s under load, 19.5 s and green alone |
| Nov 20 19:44 +04 | x86_64 | default | 330 | 321 | 9 | 0 | same tree: ctest -L etalon -j12, 330/330 in 6606 s; nine floppy-media gates soft-skipped (no .moof/.img images on this host), 27 gates of 68020 machines executed |
| Nov 21 01:29 +04 | x86_64 | default | 292 | 290 | 2 | 0 | 68020 i-cache on, fetch timing corrected (worktree at f582b779 + TODO): ctest -L 'unit\|jit\|cpu-vectors' -j8, 292/292 in 1315 s |
| Nov 21 01:51 +04 | x86_64 | default | 330 | 321 | 9 | 0 | same tree: ctest -L etalon -j12, 330/330 in 6479 s; the nine floppy-media gates soft-skipped again (no .moof/.img images on this host) |
| Nov 21 03:59 +04 | x86_64 | default | 300 | 287 | 2 | 11 | merge 20d95d0f: ctest -L 'unit\|jit\|cpu-vectors' -j8, 289/300; eleven Timeouts are self-inflicted — two archive verifications ran alongside and this run's cgroup was frozen for 11 min by mistake; rerun below |
| Nov 21 06:28 +04 | x86_64 | default | 11 | 11 | 0 | 0 | merge 20d95d0f: the eleven gates above rerun on a quiet machine, -j4: 11/11 |
| Nov 21 04:39 +04 | x86_64 | default | 330 | 321 | 9 | 0 | merge 20d95d0f: ctest -L etalon -j12, 330/330 in 6503 s; nine floppy-media gates soft-skipped (no images on this host) |
| Nov 22 10:59 +04 | x86_64 | default | 154 | 153 | 1 | 0 | 68030 PC-relative operands in program space (D46), native in the JIT through the program-space thunk; core grade review complete: ctest -L m030 -j8, 154/154 in 3172 s; census 153 executed / 1 soft-skipped (lcii_floppy144_etalon, no 1.44 MB image) / 0 failed |
| Nov 25 22:24 +04 | aarch64 | default | 320 | 319 | 1 | 0 | AArch64 machine tier m040\|m030\|etalon on 3cfd4718 (Dirk bf98107f + 16 patches, interpreter) |
| Nov 26 09:13 +04 | aarch64 | default | 320 | 319 | 1 | 0 | AArch64 machine tier m040\|m030\|etalon on 43d3ab94 (bf98107f + 19 patches), -j3, 17 530 s; cd_pressed_toc_etalon soft-skipped (no pressed disc) |
| Nov 26 20:10 +04 | aarch64 | default | 321 | 320 | 1 | 0 | AArch64 machine tier m040\|m030\|etalon on the uncommitted tree over 39845810 (bf98107f + 19 patches after the 2026-11-26 fixes to patches 4, 7, 16, 18; q605_fpsp_moveout_etalon added), -j3, 21 549 s on a host shared with other test runs |
| Nov 27 15:19 +04 | x86_64 | default | 321 | 313 | 8 | 0 | x86-64 machine tier m040\|m030\|etalon on 39bc2955 (BASE bf98107f + 19), -j3, 33 864 s; q605_fpsp_moveout_etalon executed; 8 floppy etalons soft-skipped: this host lacks the .moof images, System 6.0.8 Startup.img and a 1.44 MB HFS image (moof/floppy144/maciifdhd floppy gates) |
| Nov 28 02:26 +04 | x86_64 | default | 321 | 313 | 8 | 0 | x86-64 machine tier m040\|m030\|etalon on 329fdb1d (BASE bf98107f + 20, queue patch 20), -j3, 33 745 s; the same 8 floppy etalons soft-skipped as on 39bc2955 (images missing on this host) |
| Nov 29 16:59 +04 | aarch64 | default | 321 | 320 | 1 | 0 | AArch64 machine tier m040\|m030\|etalon on 3a101c5d (tree of e3c2366c: Dirk 35d79ce1 + 17 patches), -j3, 17 640 s; cd_pressed_toc_etalon soft-skipped (no pressed disc) |
| Dec 02 18:50 +04 | aarch64 | default | 321 | 316 | 1 | 4 | AArch64 machine tier m040\|m030\|etalon on the uncommitted tree over c7dc6fb7 (Dirk 5011f37 + 17 patches), -j3, 17 809 s; cd_pressed_toc_etalon soft-skipped (no pressed disc); 4 red: portable/pb100 boot and sleep pixel pins, moved by aa884b1's MOVEM.L (MC68000UM Table 8-10), re-pin pending |
| Dec 03 02:37 +04 | x86_64 | default | 168 | 168 | 0 | 0 | x86-64 leg on 51acb33a: ctest -L 'unit\|jit' -LE 'm040\|m030\|etalon' -j4, 168/168 executed; the 13 SST gates on their floors, identical per file to an AArch64 build of the same sources (sst68030_solo RAISE on 4 files, both hosts) |
| Dec 03 02:40 +04 | x86_64 | default | 144 | 141 | 3 | 0 | x86-64 leg on 51acb33a (Rosetta, -Werror build clean): ctest -L asset-none -LE 'm040\|m030\|etalon' -j4 while the AArch64 machine tier ran; 3 GUI smoke skips (no x86_64 GLFW); 14 asset-free gates labelled m030/m040 deferred |
| Dec 03 02:11 +04 | aarch64 | default | 375 | 370 | 1 | 4 | AArch64 machine tier m040\|m030\|etalon on c100248d (Dirk 5011f37 + 18 patches, save-state v43, with the 54 cache-inhibit map etalons), -j3, 19 480 s; cd_pressed_toc_etalon soft-skipped (no pressed disc); 4 red: portable/pb100 boot and sleep pixel pins exchanged by upstream's MOVEM.L correction (aa884b1), re-pin pending the owner |
| Dec 03 14:52 +04 | aarch64 | default | 11 | 11 | 0 | 0 | Portable/PB100 after the owner's pin exchange (portable cc4a869f52d960ad, pb100 f3c9095a373a7f28; CHANGELOG 2026-12-03 (fifth)): ctest -R 'portable\|pb100' -j1 on the uncommitted tree over 7e449dfa (Dirk 5011f37 + 18), 11/11 executed; boot, agent boot and sleep of both profiles, the four gates red in the c100248d machine tier |
| Dec 03 14:58 +04 | x86_64 | default | 309 | 308 | 1 | 0 | x86-64 machine tier m040\|m030\|etalon on ce01d584 (Rosetta, -j3), INTERRUPTED by the owner after 3 h 17: the gates counted here are the ones that completed, about 66 of the 375 selected never ran; no failure among those that ran; a complete tier remains to be replayed |
| Dec 03 21:39 +04 | aarch64 | default | 375 | 374 | 1 | 0 | full AArch64 machine tier on Dirk 5011f37 + 22 patches (harness and queue patch 22 uncommitted over bdddae25); cd_pressed_toc_etalon soft-skipped (no pressed disc); -L 'm040\|m030\|etalon' -j3 at bdddae25+ff105e19fa03, 19624 s wall |
| Dec 04 03:07 +04 | aarch64 | default | 375 | 374 | 1 | 0 | second full AArch64 machine tier on the committed tree (Dirk 5011f37 + 22 patches), same content as the Dec 03 21:39 run; run_tier.py verdict over the two: STABLE, 375 verdicts equal, median time ratio 1.00; -L 'm040\|m030\|etalon' -j3 at 0be1889a, 19645 s wall |
| Dec 04 11:24 +04 | x86_64 | default | 375 | 374 | 1 | 0 | -L 'm040\|m030\|etalon' -j3 at 67f8bdcd, 22114 s wall, HOST BUSY (times provisional) |
| Dec 04 17:34 +04 | x86_64 | default | 375 | 374 | 1 | 0 | -L 'm040\|m030\|etalon' -j3 at 67f8bdcd, 22146 s wall |
| Dec 05 01:07 +04 | aarch64 | default | 405 | 404 | 1 | 0 | JIT stage S1 (POM68K_JIT=ON, threaded only, POM68K_CPU_ENGINE=jit): 82 admitted JIT gates beside the machine tier; -L 'm040\|m030\|etalon' -j3 at 2e31e0c7+f204668b27da, 18452 s wall, env POM68K_CPU_ENGINE=jit, HOST BUSY (times provisional) |
| Dec 05 08:17 +04 | aarch64 | default | 375 | 374 | 1 | 0 | -L 'm040\|m030\|etalon' -j3 at bd891465+edd463a602b7, 19819 s wall, HOST BUSY (times provisional) |
| Dec 08 21:27 +04 | x86_64 | default | 375 | 367 | 8 | 0 | full machine tier on the queue rebased onto 6fe8598 (x86-64 host); S2b builds co-resident, times not quotable; -L 'm040\|m030\|etalon' -j8 at 125abd42, 20665 s wall |
| Dec 09 04:31 +04 | x86_64 | default | 376 | 344 | 32 | 0 | JIT stage S2b, interpreter (68040 fetch window armed): 24 gates soft-skipped for asset links missing from the worktree, rerun alone afterwards, 24 executed and green; -L 'm040\|m030\|etalon' -j12 at 2ca29dd7, 11100 s wall, HOST BUSY (times provisional) |
| Dec 09 07:48 +04 | x86_64 | default | 406 | 398 | 8 | 0 | JIT stage S2b (POM68K_JIT=ON, threaded only); -L 'm040\|m030\|etalon' -j12 at 2ca29dd7+a286d986b133, 13340 s wall, env POM68K_CPU_ENGINE=jit |
| Dec 09 17:41 +04 | aarch64 | default | 376 | 375 | 1 | 0 | -L 'm040\|m030\|etalon' -j3 at f6dcbc55, 12042 s wall, HOST BUSY (times provisional) |
| Dec 09 21:35 +04 | x86_64 | default | 376 | 375 | 1 | 0 | rebase onto 8668f3d, x86-64 leg under Rosetta (M4), interpreter; -L 'm040\|m030\|etalon' -j3 at 4e479113, 16135 s wall, HOST BUSY (times provisional) |
| Dec 10 02:13 +04 | aarch64 | default | 406 | 405 | 1 | 0 | JIT stage S2b, AArch64 leg (POM68K_JIT=ON, threaded only); -L 'm040\|m030\|etalon' -j3 at 2b6a2383, 13723 s wall, env POM68K_CPU_ENGINE=jit, HOST BUSY (times provisional) |
| Dec 10 07:22 +04 | aarch64 | default | 185 | 185 | 0 | 0 | queue patch 22 (68030 ATC hint), m030 label only; -L 'm030' -j4 at 9dd2295d, 5562 s wall, HOST BUSY (times provisional) |
| Dec 10 09:42 +04 | aarch64 | default | 110 | 110 | 0 | 0 | JIT stage S4b draft (branch jit/s4b, queue patch 23 pending): direct040 in the window loop, m040 only; -L 'm040' -j3 at 0e50626a, 3670 s wall, env POM68K_CPU_ENGINE=jit POM68K_JIT_BACKEND=direct040 |
| Dec 10 21:20 +04 | aarch64 | default | 203 | 200 | 0 | 3 | JIT stage S4b, direct040 is auto's 68040 choice: -L 'm040\|jit' in build-jit with no environment (auto resolves to direct040), 187/190 green; docs_test fails on this configuration's STATUS/CI-metrics lines as before; cpu_vectors040_jit_test and jit_backend_test failed on harness expectations written for threaded, fixed after the run (SST runner opens the fetch window on the translated side, the coverage section accepts a portable backend that claims forms) and green on re-run; against 20261210-094203-0e50626a 110 verdicts equal, none changed; -L 'm040\|jit' -j3 at 7e4166d2+f481cfe6132b, 4232 s wall, HOST BUSY (times provisional), -13 gate(s) of the roster never ran |
| Dec 10 23:18 +04 | aarch64 | default | 205 | 204 | 0 | 1 | direct040 with MOVEM and the brief indexed modes, queue patch 24, --tcflip and the combined MMU gate; -L 'm040\|jit' in build-jit with no environment, 191/192 green (docs_test fails on this configuration's STATUS/CI lines, as before); against 20261210-212049 201 verdicts equal, 2 changed (cpu_vectors040_jit_test, jit_backend_test: failed -> green); -L 'm040\|jit' -j3 at 454ee133+457c28522785, 4137 s wall, HOST BUSY (times provisional), -13 gate(s) of the roster never ran |
| Dec 11 00:33 +04 | aarch64 | default | 481 | 480 | 1 | 0 | POM68K_JIT=ON by default (owner's ruling 2026-12-10): the 68040 on direct040 (MOVEM, brief indexed modes), every other family on the interpreter; queue patch 24 on every machine; -L 'm040\|m030\|etalon\|jit' with no environment, 468/468 green; against 20261209-174128 (interpreter) 376 verdicts equal, none changed; against the S2b JIT leg 20261210-021301 406 equal, none changed; -L 'm040\|m030\|etalon\|jit' -j3 at 454ee133+22985d274afe, 12589 s wall, HOST BUSY (times provisional), -13 gate(s) of the roster never ran |
| Dec 11 04:28 +04 | aarch64 | default | 206 | 206 | 0 | 0 | direct040 through Moira's read()/write() where its probe refuses, changes of flow off the window, simple forms (speed-neutral on the Quadra 605 bench); the CI fix of 4af808da (STATUS x86_64 section, JitRuntime.cpp out of portable-only JIT builds); -L 'm040\|jit' in build (default configuration), 193/193 green; -L 'm040\|jit' -j3 at 4af808da+ef668043f573, 4249 s wall, HOST BUSY (times provisional), -13 gate(s) of the roster never ran |
| Dec 11 05:50 +04 | aarch64 | default | 206 | 206 | 0 | 0 | direct040 charges its cycles itself between two device deadlines (CpuSeam::pomDirectCharge, while the wrapper's sync() taps are idle); -L 'm040\|jit' in build, 193/193 green; -L 'm040\|jit' -j3 at 15a160bb+b3c3320648ca, 4190 s wall, HOST BUSY (times provisional), -13 gate(s) of the roster never ran |
| Dec 11 07:41 +04 | aarch64 | default | 206 | 180 | 26 | 0 | release configuration (LTO, direct040's three units without LTO): -L 'm040\|jit' in a worktree build, 193/193 green; 26 gates soft-skipped there for want of untracked data (SST corpora, CD images, Retro68 probe builds) and were re-run after cloning it, 26/26 green, 0 skips; -L 'm040\|jit' -j3 at 15a160bb+525165e12196, 3540 s wall, HOST BUSY (times provisional), -13 gate(s) of the roster never ran |
| Dec 16 00:14 +04 | x86_64 | default | 482 | 458 | 8 | 3 | Moira rebased on 990e3d5 + 23; three 68030 gates red on a moved sample instant, replayed green after the probes were fixed (see CHANGELOG 2026-12-15); -L 'm040\|m030\|etalon\|jit' -j12 at 7701c1ef+b2b67f305969, 13062 s wall; 13 gate(s) DISABLED in CMake, in the log but not run |
| Dec 16 17:52 +04 | aarch64 | default | 485 | 483 | 1 | 1 | release configuration (POM68K_LTO=ON, POM68K_NATIVE=ON), branch jit/open-items-merge be3518c5; docs_test red only for the STATUS.md registry this record regenerates; -L 'm040\|m030\|etalon\|jit' -j3 at be3518c5, 10160 s wall, HOST BUSY (times provisional), -13 gate(s) of the roster never ran |
| Dec 16 22:12 +04 | aarch64 | default | 486 | 484 | 1 | 1 | release configuration (POM68K_LTO=ON, POM68K_NATIVE=ON), branch jit/open-items-merge 09cd8a0d (Duo 280 fetch window, runMoveMM); docs_test red only for the STATUS.md registry; run_tier diff against be3518c5: 485 same verdicts, 0 changed; -L 'm040\|m030\|etalon\|jit' -j3 at 09cd8a0d, 10179 s wall, HOST BUSY (times provisional), -13 gate(s) of the roster never ran |
| Dec 17 02:48 +04 | x86_64 | default | 295 | 295 | 0 | 0 | x86_64 under Rosetta on the M4, POM68K_JIT=ON, backends threaded (+direct040), main 20555382; -L 'unit\|jit' -j6 |
| Dec 17 03:35 +04 | x86_64 | default | 112 | 112 | 0 | 0 | x86_64 under Rosetta on the M4, POM68K_JIT=ON, backends threaded (+direct040), main 082fea37; -L m040 -j6 (the Duo 280 window, runMoveMM's fix and their gates on x86-64 code) |
| Dec 18 15:50 +04 | x86_64 | default | 488 | 467 | 8 | 0 | release tier on the x86-64 host, head cdf25d22; -L 'm040\|m030\|etalon\|jit' -j12 at cdf25d22, 11714 s wall; 13 gate(s) DISABLED in CMake, in the log but not run |
| Dec 18 19:07 +04 | x86_64 | default | 114 | 114 | 0 | 0 | m040 under native040 on the x86-64 host (plain build), branch jit/native040-x64; -L 'm040' -j12 at e5dd975b+a286d986b133, 3371 s wall, env POM68K_JIT_BACKEND=native040 |
| Dec 18 22:51 +04 | x86_64 | default | 114 | 114 | 0 | 0 | release m040 under native040 on the x86-64 host, main ba1bfcad; -L 'm040' -j12 at ba1bfcad, 3557 s wall, env POM68K_JIT_BACKEND=native040 |
| Dec 19 00:01 +04 | x86_64 | default | 114 | 114 | 0 | 0 | m040 under the default backend (direct040) with the GCC forced inlines, x86-64 host (plain build), branch jit/gcc-inline; -L 'm040' -j12 at 9ce19f76+98b636abf3b3, 3571 s wall |
| Dec 19 13:45 +04 | x86_64 | default | 114 | 114 | 0 | 0 | release, default backend (direct040 on the 68040) with MULU.W/MULS.W, the zero-entry backoff and the debt-gate proof (CHANGELOG 2026-12-19 (second)); -L 'm040' -j8 at 3f55674c+d71e0bc9834a, 4270 s wall |
| Dec 22 15:55 +04 | x86_64 | default | 114 | 114 | 0 | 0 | m040 under native040 on the x86-64 host (plain build of the merged tree), x86-64 emitter compacted and pomDirectProbe's page table (CHANGELOG 2026-12-22); -L 'm040' -j8 at 037680a7+916e5d9dd6d1, 4805 s wall, env POM68K_JIT_BACKEND=native040, HOST BUSY (times provisional) |
| Dec 22 17:15 +04 | x86_64 | default | 114 | 114 | 0 | 0 | m040 under the default backend (direct040 on the 68040) with pomDirectProbe's page table, x86-64 host (plain build of the merged tree; CHANGELOG 2026-12-22); -L 'm040' -j12 at 037680a7+916e5d9dd6d1, 3880 s wall |
| Dec 22 17:16 +04 | x86_64 | default | 1 | 1 | 0 | 0 | jit_program_fuzz_040_fine_test alone, same tree; -L 'asset-none' -j1 at 037680a7+916e5d9dd6d1, 153 s wall, HOST BUSY (times provisional) |
| Dec 22 17:42 +04 | x86_64 | default | 214 | 212 | 1 | 1 | asset-none on the x86-64 host (plain build of the merged tree with the 2026-12-22 documents); jit_program_fuzz_040_fine_test timed out at 900 s beside the other fuzz sets (553 s on average there, 153 s alone in the next row); dir2hfs_selftest soft-skipped (no .venv-tools in the worktree); -L 'asset-none' -j6 at 037680a7+fee08dfe31a7, 1306 s wall, HOST BUSY (times provisional) |
| Dec 22 18:04 +04 | x86_64 | default | 11 | 11 | 0 | 0 | the 68040 rows of the jit label no tier runs (Quadra 605 locksteps under auto, direct040, native040, blocks, noaccess; jit_sst68040*), same tree; -L 'jit' -j4 at 037680a7+fee08dfe31a7, 175 s wall, HOST BUSY (times provisional) |
| Dec 22 20:29 +04 | x86_64 | default | 214 | 213 | 1 | 0 | release asset-none on the x86-64 host after the full LTO relink; jit_program_fuzz_040_fine_test passed in 895 s of its 900 s timeout beside the other fuzz sets; dir2hfs_selftest soft-skipped (.venv-tools bound to the python3.12 a system upgrade removed); -L 'asset-none' -j6 at 6ce7a8dd, 1224 s wall, HOST BUSY (times provisional) |
| Dec 22 20:50 +04 | x86_64 | default | 500 | 479 | 8 | 0 | release machine tier on the x86-64 host (x86-64 emitter compacted, pomDirectProbe's page table; CHANGELOG 2026-12-22): 500 verdicts equal to 20261220-030548-2b0df29c's, median time x1.02, the same 8 soft-skips (.moof and 1.44 MB media absent from disks35/); -L 'm040\|m030\|etalon\|jit' -j12 at 6ce7a8dd, 11295 s wall; 13 gate(s) DISABLED in CMake, in the log but not run |
| Dec 23 04:14 +04 | x86_64 | default | 214 | 214 | 0 | 0 | release asset-none on the corrected tree (fine-slice set at 1800 s, .venv-tools recreated, census fix; CHANGELOG 2026-12-23 (release)), host otherwise idle; jit_program_fuzz_040_fine_test 888 s; -L 'asset-none' -j6 at 8b490be2+394e7478bb25, 1212 s wall |
| Dec 23 20:40 +04 | x86_64 | default | 217 | 217 | 0 | 0 | release LTO; host busy at the start; -L 'asset-none' -j12 at 0aa81583, 106 s wall, HOST BUSY (times provisional) |
| Dec 23 20:44 +04 | x86_64 | default | 503 | 482 | 8 | 0 | release LTO; median time x1.03 against 20261222-205028-6ce7a8dd; -L 'm040\|m030\|etalon\|jit' -j12 at 0aa81583, 11581 s wall; 13 gate(s) DISABLED in CMake, in the log but not run |
| Dec 24 15:39 +04 | aarch64 | default | 114 | 114 | 0 | 0 | release configuration (POM68K_LTO=ON, POM68K_NATIVE=ON), native040 on the AArch64 emitter: first machine tier under it since its move of 2026-12-18; -L 'm040' -j3 at 527d5217, 2612 s wall, env POM68K_CPU_ENGINE=jit POM68K_JIT_BACKEND=native040 |
| Dec 24 16:24 +04 | aarch64 | default | 217 | 217 | 0 | 0 | release configuration, the fuzz harness recording written pages on macOS; -L 'asset-none' -j4 at 0d6a8ae6, 39 s wall, HOST BUSY (times provisional) |
| Dec 24 16:25 +04 | aarch64 | default | 503 | 489 | 1 | 0 | release configuration (POM68K_LTO=ON, POM68K_NATIVE=ON), default engines: first AArch64 machine tier since 09cd8a0d (2026-12-16); -L 'm040\|m030\|etalon\|jit' -j3 at 0d6a8ae6, 9761 s wall, HOST BUSY (times provisional); 13 gate(s) DISABLED in CMake, in the log but not run |
| Dec 24 21:51 +04 | aarch64 | default | 217 | 217 | 0 | 0 | native040's A64 emitter on the compact charge; -L 'asset-none' -j4 at de291e27, 46 s wall, HOST BUSY (times provisional) |
| Dec 24 21:53 +04 | aarch64 | default | 114 | 114 | 0 | 0 | m040 under native040, the A64 emitter on the compact charge; -L 'm040' -j3 at de291e27, 2290 s wall, env POM68K_CPU_ENGINE=jit POM68K_JIT_BACKEND=native040, HOST BUSY (times provisional) |
| Dec 24 22:31 +04 | aarch64 | default | 227 | 214 | 0 | 0 | native040's A64 emitter on the compact charge; default engines; -L 'm040\|jit' -j3 at de291e27, 3241 s wall; 13 gate(s) DISABLED in CMake, in the log but not run |
| Dec 25 01:18 +04 | aarch64 | default | 206 | 206 | 0 | 0 | M4, release, tree d7f3f186: the 68030 memory path (queue patch 25); -L 'm030' -j3 at d7f3f186, 4783 s wall, HOST BUSY (times provisional) |
| Dec 25 03:03 +04 | aarch64 | default | 218 | 218 | 0 | 0 | M4, release, tree 9b30f317: auto on native040 for the 68040; -L 'asset-none' -j4 at 9b30f317, 46 s wall, HOST BUSY (times provisional) |
| Dec 25 03:04 +04 | aarch64 | default | 498 | 484 | 1 | 0 | M4, release, tree 9b30f317: auto on native040 for the 68040; the soft skip is cd_pressed_toc_etalon (no pressed disc on this host); -L 'm040\|etalon\|jit' -j3 at 9b30f317, 7468 s wall, HOST BUSY (times provisional); 13 gate(s) DISABLED in CMake, in the log but not run |
| Dec 25 19:22 +04 | aarch64 | default | 506 | 492 | 1 | 0 | M4, release configuration; the class that compiles runs shared by the 68040 and native030; -L 'm040\|etalon\|jit' -j3 at 252cfb45, 7469 s wall, HOST BUSY (times provisional); 13 gate(s) DISABLED in CMake, in the log but not run |
| Dec 26 16:22 +04 | aarch64 | default | 512 | 498 | 1 | 0 | M4, release configuration; native030 reads memory, the run bound fixed for native040 too; the 32 V8 machine gates also green with native030 asked for; -L 'm040\|m030\|etalon\|jit' -j3 at 6f7b1889, 7457 s wall, HOST BUSY (times provisional); 13 gate(s) DISABLED in CMake, in the log but not run |
| Dec 27 20:36 +04 | aarch64 | default | 512 | 498 | 1 | 0 | M4, release configuration; native030 writes memory and calls; the 33 V8 machine gates also green with native030 asked for (run 20261227-234735); -L 'm040\|m030\|etalon\|jit' -j3 at 25c754b2, 7560 s wall, HOST BUSY (times provisional); 13 gate(s) DISABLED in CMake, in the log but not run |
| Dec 28 05:22 +04 | aarch64 | default | 520 | 506 | 1 | 0 | release tier m040\|m030\|etalon\|jit on 54d4207d (M4), native030 by default on the 68030; -L 'm040\|m030\|etalon\|jit' -j3 at 54d4207d, 6141 s wall, HOST BUSY (times provisional); 13 gate(s) DISABLED in CMake, in the log but not run |
