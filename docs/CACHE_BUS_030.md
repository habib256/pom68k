# 68030 cache-control pins and bus termination on the emulated boards

*Opened 2026-12-02. It records what the MC68030 does with CIIN, /CDIS,
CIOUT, DSACKx, STERM and CBREQ/CBACK, what each Macintosh board POM68K
emulates wires to those pins, what the ROMs do with them, and what POM68K
and Moira model today. Implemented 2026-12-03: CIIN answered by each board
(§ 2, § 6) and the MMU mapping each ROM and System sets up, measured at the
Finder (§ 4.3); the gates are in § 7. /CDIS implemented the same day:
Moira's input (queue patch 16) and the GLUE boards' VIA2 PB0 relay (§ 3,
§ 6). Bus termination, the same day: Moira's `sterm()` delegate (queue
patch 17) and each 68030 board's `busPort()` relay (§ 6, table in
`tests/bus_port_board.tsv`), every board still answering what it answered
before; the per-board switches are `TODO.md`'s.*

Grades follow `CLAUDE.md` § Evidence grades. Schematic page numbers are
one-based PDF pages; sheet numbers are the drawing's own where it prints
them.

## 0. Sources

| Id | Document | Where |
|---|---|---|
| UM030 | MC68030UM-1989, second edition (`tests/core_manuals.lock`, sha256 `ff92925a7eb72268ab6ea9cddd2967e25e4708e4930cc759e59810641cc0b288`) | URL in the lock |
| GMFH | *Guide to the Macintosh Family Hardware*, 2nd ed., 1990 | https://vintageapple.org/inside_o/pdf/Guide_to_Macintosh_Family_Hardware_2nd_Edition_1990.pdf |
| DCD3 | *Designing Cards and Drivers for the Macintosh Family*, 3rd ed., 1992 | https://www.vintageapple.org/inside_o/pdf/Designing_Cards_and_Drivers_for_the_Macintosh_Family_3rd_Edition_1992.pdf |
| SCH | Apple engineering schematics: `mac_iicx.pdf` (050-0245-A), `mac_iici.pdf`, `se30_original.pdf` (050-0253-01), `se30.pdf` (KiCad redraw of 050-0253-01), `lc_ii.pdf` (051-0021 rev B), `classic_ii.pdf`, `color_classic.pdf`, `powerbook_140_cpuboard.pdf` (050-0410), `powerbook_duo_metropolis_evt.pdf` | https://www.macdat.net/files/pdf/apple/schematics/apple/ + file name |
| ROMSRC | Apple ROM source, `elliotnunn/mac-rom` @ `f40a647e760c6b74c708472276c5ec08ec2e4945` | https://github.com/elliotnunn/mac-rom |
| ROM | The user-provided ROM images, named by checksum (private inputs, read locally) | — |

No PDF, ROM or image is kept in this repository.

## 1. What the MC68030 does with these pins [B]

| Pin | Behaviour | UM030 |
|---|---|---|
| CIIN | Sampled on a read cycle; asserted, the data is not cached. A device that cannot drive its full port width must assert it on every cycle of a cache entry. Ignored on writes, on table searches, when the cache is disabled or CIOUT is asserted. | § 6.1, PDF p. 305; § 6.1.3.1, p. 312; § 7.2.10, p. 347 |
| /CDIS | Disables both caches whatever CACR EI/ED say. It does not flush them: the entries are kept and serve again once CDIS is negated. Intended for in-circuit emulators, to freeze the internal state at a breakpoint. | § 5.11.1, p. 301; § 6.1, p. 305; § 1, p. 29 |
| CIOUT / MMU CI | The CI bit of the ATC entry or TT register for the access; asserted, both caches are ignored for an access that goes to the bus. An access is cachable only if the cache is enabled, CDIS, CIIN and CIOUT are negated and the MMU validates it. | § 6.1, p. 307 |
| CACR EI/ED | Clearing EI or ED disables that cache without flushing it; re-enabled, the valid entries are used again. | § 6.3.1.6 and § 6.3.1.11, p. 321 |
| DSACK1/0 | Ends an asynchronous cycle and gives the port width: L/L 32 bits, L/H 16 bits, H/L 8 bits. A long word to a 16-bit port takes two cycles, to an 8-bit port four. At least three clocks per cycle. | § 7.1.7, p. 326; § 7.2.1 Table 7-1, pp. 327-328; § 7.2.9, p. 345 |
| Cacheable fill on a narrow port | The port size must be the same across each aligned long word, and the port must drive its full width whatever SIZ says. A single-entry fill always loads a whole long word, in as many cycles as the port needs. | § 7.2.5, p. 342; § 6.1.3.1, p. 312; § 7.2.7, p. 344 |
| STERM | Synchronous termination, 32-bit port only, minimum two clocks. STERM and DSACKx must never be asserted in the same cycle. | § 7.1.7, p. 326; § 7.2.10, pp. 346-347 |
| CBREQ / CBACK | The CPU asks for a burst (CBREQ) on a tag miss or a line with no valid entry, if the cache and its IBE/DBE bit are enabled. A burst needs a 32-bit port that terminates with STERM **and** asserts CBACK. After the first cycle, the next long words latch on successive clocks at best. **CBACK is ignored on any cycle terminated by DSACKx**, so a DSACK port always gets a single-entry fill. | § 6.1.3.2, p. 316; § 7.2.6, p. 342; § 7.2.8, p. 345; § 7.2.10, p. 346 |
| Reset | Clears every valid bit and every CACR bit, so both caches start disabled. | § 6.2, p. 319 |

The manual does not give a sample window or latency for /CDIS. It also
does not say whether a write hit updates a cache that is disabled
(§ 6.1.2, p. 309, covers frozen caches only).

## 2. CIIN on the boards [B]

Earlier reading of the same schematics, re-checked against the sheets
cited here unless marked.

| Board | CIIN | Source |
|---|---|---|
| IIcx | UK10 L1 on the `030PU` pull-up net, with CBACK (J1) and STERM (G1) | SCH 050-0245-A, PDF p. 1 |
| SE/30 | CIIN*, CBACK*, STERM* held by RP8 (1K) only | SCH `se30.pdf` PDF pp. 1 and 8 (redraw; the original's pull-up sheet is not re-checked) |
| IIci | CPU pin 122 on `030PU`, pulled up by 1K (R59) | SCH `mac_iici.pdf` PDF pp. 5 and 17 |
| LC II | CIIN* to TP173, R106 4.7K pull-up | SCH 051-0021, PDF p. 2 |
| Classic II | CIIN to TP161, pull-up | SCH `classic_ii.pdf` PDF p. 2 |
| Color Classic | CIIN* with R118 4.7K pull-up to sheet 15, the test-point list | SCH `color_classic.pdf` PDF p. 1 |
| PowerBook 140/170 | CIIN/ to TP337, 10K pull-up | SCH 050-0410, PDF p. 2 |
| Duo (EVT) | Pin 122 has no off-sheet label on sheet 1. "Pull-up only" is taken from the earlier reading. | SCH `powerbook_duo_metropolis_evt.pdf` PDF p. 1 |

No board read drives CIIN. Cache inhibition for I/O must therefore come
from the MMU's CI bit (§ 4.3).

Each 68030 board's memory class states this as `static constexpr bool
ciin(uint32_t)` returning `false`, with the grade and sheet above in its
comment (`src/MacIIMemory.h`, `V8Memory.h`, `RbvMemory.h`, `Pb030Memory.h`,
`MscMemory.h`; `IIfxMemory.h`, `SonoraMemory.h`, `VaspMemory.h` carry [F]
with what settles them). `MoiraCpu::ciin` relays it through
`pom68k::boardCiin` (`src/MoiraCpu.h`), which falls back to `false` only
for a class that states nothing (the 68020 and 68040 boards; Moira consults
CIIN on the 68030 layout only). The relay is one virtual call per 68030
cache miss, as the delegate's default was, and the answer inlines away.
`ciin_board_test` holds every 68030 profile of the catalogue to `false`.

## 3. /CDIS on the boards

| Board | /CDIS | Grade, source |
|---|---|---|
| IIcx | VIA2 UH6 PB0 (pin 10) wired straight to UK10 H12; no discrete pull-up on either sheet | [B] SCH 050-0245-A, PDF pp. 1 and 4 |
| SE/30 | VIA2 UK11 PB0 (pin 10) to CDIS*; RP7 and RP8 do not include it | [B] SCH `se30_original.pdf` PDF p. 4; redraw PDF pp. 1, 4, 8 |
| Mac II (68020), IIx | v2CDis = VIA2 PB0, "0 = disable main processor's instruction and data caches (SE/30 and Macintosh II family)" | [B] GMFH Table 4-15, PDF p. 213; p. 196. Schematics not read |
| IIci | The CPU's CDIS* is only pulled up by 1K, with no RBV link. RBV pin 118 (CEN) drives **CDISRBV\*** to the cache connector J13, and pin 119 drives CFLUSH\* to J13. GMFH's "/CEnable, 1 = disable cache card" is that pin, not the CPU's /CDIS. | [B] SCH `mac_iici.pdf` PDF pp. 5, 10, 17; GMFH p. 196, p. 213 |
| LC II | CDIS* to TP147, R58 4.7K pull-up | [B] SCH 051-0021, PDF p. 2 |
| Classic II | CDIS* to TP159, pull-up | [B] SCH `classic_ii.pdf` PDF p. 2 |
| Color Classic | CDIS* 4.7K pull-up to the sheet-15 test-point list | [B] SCH `color_classic.pdf` PDF p. 1 |
| PowerBook 140/170 | CDIS/ to TP128, 10K pull-up, no link to the motherboard | [B] SCH 050-0410, PDF p. 2 |
| Duo (EVT) | Pin 71 has no off-sheet label | [F] |
| IIsi, IIfx, Sonora, VASP, Niagra, Pangola, Mac TV | not read | [F] |

Conflicts with the ROM source:
- ROMSRC `Internal/Asm/HardwarePrivateEqu.a:774` reads `v2CDis2 EQU 6 ; On Tim the CDIS is on pb6`, and `OS/IoPrimitives/PowerMgrPrimitives.a:3381` clears that bit before sleep [C]. Sheet 050-0410 shows a pull-up only. The [B] schematic decides for that board; the equate may describe another board revision ([F]).
- ROMSRC `Interfaces/AIncludes/HardwareEqu.a:547` comments `v2CDis` as "cache disable (when 1)". GMFH and the direct wire onto an active-low pin say 0 disables. [B] wins.

The 68020's /CDIS (Mac II, II FDHD) acts on its instruction cache the
same way: "The assertion of CDIS disables the cache, regardless of the
state of the E-bit in the CACR" (MC68020UM-1992 § 4.3, PDF p. 47), and
"CDIS does not flush the instruction cache; entries remain unaltered and
become available again when CDIS is negated" (§ 3.10, p. 43) [B].

**Modelled (2026-12-03).** Moira takes the pin as an input
(`setCDIS()`/`getCDIS()`, queue patch 16): while it is asserted both caches
are inactive, nothing is flushed and the CACR keeps its value. Only
`MacIIMemory` drives it, from VIA2 PB0, for the five GLUE profiles (II,
II FDHD, IIx, IIcx, SE/30): asserted while DDRB bit 0 = 1 and ORB bit 0 = 0,
recomputed on every VIA2 ORB or DDRB write, on reset and after a state load
(`MacIIMemory::cdisAsserted`, `updateCdis`). An input PB0 is taken as
negated, which is [F] (§ 8, item 1). Every other board leaves the pin
negated: its /CDIS is pulled up (the rows above) or not read ([F]), and
`glue_cdis_test` fails if another source file calls `setCDIS()`.

## 4. What the ROMs do [C]

### 4.1 VIA2 port B

- ROMSRC `Interfaces/AIncludes/HardwareEqu.a:1205-1221`: `v2BOut` makes PB0 an input ("cache disabled (input when not in use)"), and `v2BInit` sets its output-register bit to 1.
- ROM 97221136 (II FDHD, IIx, IIcx, SE/30), at $00714-$0073C: `movea.l #$50F02000,a0` then `move.b #$05,(a0)` (port B) and `move.b #$80,$400(a0)` (DDRB) — PB0 stays an input.
- No ROMSRC code writes `v2CDis`. HWPriv's cache selectors touch the CACR only. The RBV's `RvCDis` (`RvBInit`, `HardwareEqu.a:1072`) concerns the IIci cache card, which `EnableExtCache` drives (`OS/StartMgr/StartInit.a:1437`).

**Consequence:** no shipping ROM drives /CDIS, so at the Finder the caches
are pin-enabled. Their level while PB0 is an input is [F] (§ 8).

### 4.2 CACR

| ROM (checksum) | CACR written | Offset |
|---|---|---|
| 368CADFE IIci, 36B7FB6C IIsi, 4147DD77 IIfx, 3193670E Classic II, 35C28F5F LC II | $00002000 (WA probe), then **$00003919** = WA, DBE, CD, ED, IBE, CI, EI | `move.l` at $00090 ($00092 on the IIci) and at $00186; ROMSRC `OS/StartMgr/StartInit.a:1427-1436` |
| 97221136 II FDHD/IIx/IIcx/SE/30 | $2909 probe at $3F74A, then ED cleared again. HWPriv swaps at $3F7FA-$3F854 change only EI, CI, ED and CD. Never IBE or DBE. | ROM disassembly |

Measured in POM68K (an emulator observation, not hardware): System 7.0
idling at the Finder on an SE/30 writes CACR = `$2109` (WA, ED, CI, EI),
22 times a frame (`CHANGELOG.md`, 2026-11-12 (eighth)). The five later
ROMs above leave both burst enables set; whether the System clears them
on those boards is item 9 of § 8.

### 4.3 MMU cache-inhibit mapping

ROMSRC `OS/MMU/MMUTables.a:309` and `:457-471` define bit 5 of a template
entry as the cache-inhibit flag (`cInhibit`). The per-decoder 68030
template data is not in that source tree, and a scan of the 97221136 and
368CADFE images did not locate the tables. The templates themselves stay
unread ([F], § 8); the tables they produce were measured instead.

**Measured at the Finder, 2026-12-03** (`tests/CacheInhibitProbe.h`, the
`*_cimap*_etalon` gates). Each 68030 boot etalon, once its Finder verdict
is in, reads TC, CRP, SRP, TT0, TT1 and CACR, then resolves every logical
page of the 4 GB space for supervisor (FC 5) and user (FC 1) data reads
through the TT registers and the tables (`tests/Mmu030Walk.h`, no history
written) into what the board decodes: RAM, ROM, I/O, video or slot space.
This is a [C]-grade observation of what each ROM and System build in
POM68K, not a hardware measurement. Notation: T reached through the
tables, X through a TT register; c no page CI, C every page CI, m mixed;
– not reachable. Supervisor and user tables were identical everywhere
(SRE clear, SRP unused).

| Profiles | ROM | System | Mode | TC | TT0 / TT1 | RAM | ROM | I/O | Video | Slot |
|---|---|---|---|---|---|---|---|---|---|---|
| IIx, IIcx, SE/30 | 97221136 | 6.0.7 | 24 | $80F84500 | off | Tc | Tc | TC | TC | TC |
| IIfx | 4147DD77 | 7.5 | 24 / 32* | $80F84500 / $80F05750 | off | Tc | Tc | TC | TC | TC |
| IIci | 368CADFE | 7.5 | 32 / 24* | $80F05750 / $80F84500 | off | Tc | Tc | TC | – | TC |
| IIsi | 36B7FB6C | 7.5 | 24 / 32* | $80F84500 / $80F05750 | off | Tc | Tc | TC | – | TC |
| LC II | 35C28F5F | 7.5.5 | 24 | $80F84500 | off | Tm (1) | Tc | TC | TC | Tm (2) |
| LC II | 35C28F5F | 7.5.5 | 32* | $80F05750 | off | Tm (3) | Tm (3) | TC | TC | Tm (3) |
| Classic II | 3193670E | 7.5 | 24 | $80F84500 | off | Tm (1) | Tm (4) | TC | TC | Tc |
| Classic II | 3193670E | 7.5 | 32* | $80F05750 | off | Tm (5) | Tc | TC | – | Tc |
| Color Classic, Mac TV | ECD99DC0, EAF1678D | 7.5 | 24 | $80F84500 | off | Tc | Tc | TC | TC | Tm (6) |
| Color Classic, Mac TV | ECD99DC0, EAF1678D | 7.5 | 32* | $80F05750 | off | Tm (3) | Tm (3) | TC | TC | Tm (3) |
| LC III, LC III+, LC 520 / LC 550, Color Classic II | ECBBC41C / EDE66CBD | 7.5.3 / 7.5 | 24 | $80D86500 | off | Tc | Tc | TC | TC | TC |
| same | same | same | 32* | $80D07750 | $600F8507 / $807F8507 | Tc | Tc | TC | XC | XC |
| IIvx, IIvi | 4957EB49 | 7.5 | 24 / 32* | $80D86500 / $80D07750 | off | Tc | Tc | TC | TC | TC |
| Duo 210, 230, 250 / 270c | ECFA989B / 0024D346 | 7.5.5 | 24 | $80D86500 | off | Tc | Tc | TC | – | TC |
| PowerBook 150 | FDA22562 | 7.5.5 | 32 | $80D07750 | $600F8507 / $807F8507 | Tc | Tc | TC | XC | XC |
| PowerBook 140, 145, 145B, 170 | 420DBFF3 | 7.5.5 | 24 | $80F84500 | off | Tc | Tc | TC | **Tc** | – |
| same | same | same | 32* | $80F05750 | off | Tc | Tc | TC | **Tc** | TC |
| PowerBook 160, 165, 180, 165c, 180c | E33B2724 | 7.5.5 | 24 | $80D86500 | off | Tc | Tc | TC | TC | TC |
| same | same | same | 32* | $80D07750 | $600F8507 / off | Tc | Tm (7) | TC | TXC | TC |

\* forced through PRAM $8A (ROMSRC `Internal/Asm/InternalOnlyEqu.a:183-190`:
bit 0 `MMStartMode`, bit 2 `MMSysheap`); the other mode is the one each
board's own PRAM gives. Over 120 Finder frames CACR read a constant
$3111 (WA, DBE, ED, IBE, EI: the later ROMs' $3919 without its CD and CI
clear bits, which do not read back) on every machine but the GLUE boards,
which read $2101 (WA, ED, EI) under System 6.0.7. The data cache is
therefore on at the Finder everywhere, and System 7.5.x leaves both burst
enables set (item 9 of § 8, for these System versions).

Mixed classes, by their first logical runs:
1. RAM: logical $D00000-$D0FFFF (LC II) or $E00000-$E0FFFF (Classic II)
   → physical $9F0000, the top 64 KB of the V8 RAM space, CI.
2. Slot: logical $B00000-$BFFFFF → $B00000, the V8's open bus, cachable.
3. The V8 decodes A31 and A23-A0 only (`V8Memory.cpp` `read8`), so the
   32-bit map's slot and I/O windows alias RAM and ROM on this decode: the
   real RAM ($0-$9FFFFF) and ROM ($40A00000 → $A00000) are cachable, their
   aliases CI.
4. ROM: logical $E10000-$EFFFFF → $A00000, the ROM seen again, CI.
5. RAM: logical $FEE00000-$FEE0FFFF → $9F0000, CI (the Eagle framebuffer
   at the top of RAM).
6. Slot: logical $E00000-$EFFFFF → $FE000000 and $FC0000-$FCFFFF → $E00000
   (Color Classic) or $B00000 (Mac TV), CI.
7. ROM: logical $FEF60000-$FEFFFFFF → $40800000, CI.

**The invariant holds on all 31 profiles in every mode measured: no
logical page reaches the I/O space cachable**, so with CIIN negated the
data cache never holds a device register. The 68030 boards' video is
cache-inhibited too, except the Jaws PowerBooks (140, 145, 145B, 170),
whose $FEE00000 VRAM is mapped cachable in both modes: harmless with a
write-through data cache and a framebuffer only the CPU writes (§ 6.1.2 of
UM030), and recorded, not changed. Not measured: 32-bit on the GLUE boards
(System 6.0.7 has no 32-bit mode and the 97221136 ROM is not 32-bit
clean), and 32-bit on the Duos and 24-bit on the PowerBook 150, whose PRAM
lives in the PG&E MCU's memory, where the probe has no mapping of XPRAM
$8A (`MscMemory::loadPram` restores it as a whole image).

## 5. Bus termination and width per region

| Board | RAM | ROM | I/O | Slots / PDS / video | Source |
|---|---|---|---|---|---|
| II, IIx, IIcx, SE/30 (GLUE) | 32-bit DSACK, no STERM | 32-bit DSACK | GLUE /DSACK0 only: 8-bit, with wait states and SCSI hold-off | NuBus [F] | [B] GMFH PDF pp. 136, 173, 177; DCD3 PDF p. 55 (32-bit data bus), p. 358 (SE/30 RAM DSACK0+1); SCH IIcx p. 1 and SE/30 p. 8 (STERM pulled up) |
| IIci (RBV + MDU) | MDU STERM (pin 89) with **CBACK (pin 95)**: burst | [F] | MDU /DSACK0 only (pin 81): 8-bit | Video in RAM bank A; NuBus [F] | [B] SCH `mac_iici.pdf` PDF p. 7; GMFH p. 234 (burst, 36.36 MB/s), p. 263 (cache card burst 5-2-2-2), p. 181 (MDU /DSACK0) |
| IIsi | MDU STERM only, burst | [F] | [F] | — | [B] DCD3 PDF p. 69, p. 358, p. 385 |
| IIfx (FMC + OSS) | FMC burst | FMC burst | OSS DSACKx per region | [F] | [B] GMFH PDF pp. 158-159 |
| LC, LC II (V8) | 16-bit: the V8 drives both DSACK lines and sees D16-D31 only | 32-bit wiring: four x8 ROMs on D0-D31; V8 code inferred | [F] | — | [B] SCH 051-0021 PDF pp. 2, 3, 6; DCD3 Table 12-1, PDF p. 307 (LC: 16-bit RAM, 32-bit ROM) |
| Classic II | 16-bit (as LC II) | 32-bit wiring: four x8 on D0-D31 (sheet 5); FPU/ROM slot 16-bit, /DSACK1 only, D16-D31 | [F] | — | [B] SCH `classic_ii.pdf` PDF pp. 2, 5; DCD3 PDF pp. 526-530 |
| Color Classic, Mac TV | [F] | [F] | [F] | — | STERM, CBACK, CIIN pulled up on the Color Classic (SCH PDF p. 1) |
| PowerBook 140/170 (Jaws) | 32-bit, two wait states; STERM to TP341 with pull-up | [F] | [F] | — | [B] DCD3 PDF pp. 505-506; SCH 050-0410 PDF p. 2 |
| Duo (EVT, MSC) | MSC STERM (pin 98), CBREQ (100), **CBACK (101)**: burst-capable | [F] | MSC /DSACK0 only, D24-D31 | — | [B] SCH Duo EVT PDF p. 8 (U20) |
| Sonora, VASP, Niagra, Pangola | [F] | [F] | [F] | [F] | not read |

**Correction to the earlier CIIN reading.** CBACK is not tied inactive
on every board. The IIci's MDU drives it (shared with J13-115), and so
does the Duo EVT's MSC (to sheets 1 and 15). On the IIcx, SE/30, LC II,
Classic II, Color Classic and PowerBook 140, CBACK is a pull-up or test
point, as read before.

## 6. What POM68K and Moira model today

The vendored core is `extern/moira/Moira`. Its base revision is recorded in
`extern/moira/patches/BASE`. Its `dsack()` delegate (`extern/moira/Moira/MoiraInterface.h:166`)
defaults to `DSACK_16`. Every model on the `Core::C68020` path (68020,
68030, 68040) consults it in four places:
- data reads and writes: `readLongSplit` at `extern/moira/Moira/MoiraDataflow_cpp.h:694-718`, plus the word paths;
- the 020/030 cache fills (`burstFill()` reads through `read32`);
- the code-fetch charge, `portSize` at `extern/moira/Moira/MoiraDataflow_cpp.h:1023-1038`: +2 for a fill, +4 more on a narrow port;
- the 68030 burst decision, `burstAcknowledged()` at `extern/moira/Moira/Cache/Cache.cpp:101-106`.

Queue patch 17 (2026-12-03) adds the `sterm()` delegate
(`extern/moira/Moira/MoiraInterface.h:209`): 0 for a DSACK-terminated port,
`STERM`, or `STERM | CBACK`. A 68030 miss with IBE or DBE set bursts only
from a 32-bit port answering both (`burstAcknowledged()`, UM030 § 6.1.3.2,
§ 7.3.7), and a 68030 instruction fill from a 32-bit DSACK port costs one
clock more than the two the fill is charged (§ 11.3.3, § 7.2.8, § 7.2.10).
Its default is `STERM | CBACK` on a 32-bit port, else 0: the behaviour
before the patch. It is asked on a 68030 miss from a 32-bit port only.

`burstFill()` (`extern/moira/Moira/Cache/Cache.cpp:96-113`) charges no
cycle for the three extra long words ([F], § 8). `ciin()`
(`extern/moira/Moira/MoiraInterface.h:182`) is asked on a 68030 miss
(`externallyInhibited`, `extern/moira/Moira/Cache/Cache.cpp:94-97`).

Moira's /CDIS input is queue patch 16: `ICache::refresh()` and
`DCache::refresh()` (`extern/moira/Moira/Cache/Cache.cpp:124-128`,
`:224-228`) compute `active` from `emulated`, the CACR and `!cdis`, and
`Moira::setCDIS()` calls both on a change. The data paths test it before
`readDataCache` (`extern/moira/Moira/MoiraDataflow_cpp.h:1241`) and
`writeDataCache` (`extern/moira/Moira/MoiraDataflow_cpp.h:1276`).

The MMU's CI bit reaches the caches through `Moira::translate()`. Upstream's
PR #65 (`5fee18c`, 2026-12-11; a queue patch from 2026-12-03 until the
rebase of 2026-12-15) makes the 68030's transparent translation registers
act with TC.E clear (UM030 § 9.7.3), and queue patch 18 ORs the CI bits of
two matching registers (§ 9.3); before them a TT register's CI
was lost while TC.E was clear, and only the first match's counted. The
address is unchanged either way (a transparent translation is the identity),
so the cache-inhibit attribute is the only difference.

Each 68030 board answers both through its memory class (2026-12-03): a
`static constexpr BusPort busPort(uint32_t)` (`src/BusPort.h`: the DSACK
code and the STERM/CBACK flags) with the per-region evidence and grades in
its comment, relayed by `pom68k::boardBusPort` to the `MoiraCpu::dsack()`
and `sterm()` overrides (`src/MoiraCpu.h`), as CIIN is. A class that states
nothing gets Moira's defaults (the 68040 boards, whose `Moira040Cpu` keeps
its own `dsack()`, and the Portable). Each answer is still the one the
machine had before, the same at every address:

| Memory class | `busPort()` | Boards | Before |
|---|---|---|---|
| `MacIIMemory` | 32-bit, `STERM \| CBACK` | II, II FDHD, IIx, IIcx, SE/30 | `Cpu020`'s fixed `DSACK_32`, Moira's default termination |
| `V8Memory` | 16-bit | LC, LC II, Classic II, Color Classic, Mac TV | `Cpu030`'s fixed `DSACK_16` |
| `RbvMemory`, `IIfxMemory`, `SonoraMemory`, `VaspMemory`, `Pb030Memory`, `MscMemory` | 16-bit | IIci, IIsi, IIfx, Sonora, VASP, PowerBooks, Duos | Moira's default `DSACK_16` |
| (`Moira040Cpu`) | `DSACK_16` | 68040 boards (the 040 has no DSACK sizing; a calibration choice) | unchanged, `src/Moira040Cpu.h:226` |

Every override compiles to a constant return, as the wrappers' fixed
`dsack()` did. `tests/bus_port_board.tsv` holds one row per board and
region: bounds, the hardware's width and termination with grades and
sources (§ 5), and the modelled answer; `bus_port_board_test` checks each
class against the model columns and lists the rows where the model still
differs from the hardware (15 on 2026-12-03, the `bus-port-pending`
comments). `grep -rn bus-port-pending src/` lists the classes to switch.

`ciin()` is each board's (`*Memory::ciin()`, relayed by `MoiraCpu::ciin`,
§ 2): negated everywhere. `read32` is always two `read16` calls
(`src/MoiraCompat.h:355-361`). The cache `refresh()` is
called after a state load, by Dirk's `serialize()`
(`extern/moira/Moira/MoiraSerialize_cpp.h:90-91`). The GLUE VIA2
port B reads PB0 high as an input (`setInB`, `src/MacIIMemory.cpp:168`);
`MacIIMemory::updateCdis()` routes PB0, when the VIA drives it, to the
CPU's /CDIS (§ 3). The IIci RBV's cache-card bits drive
nothing, which is correct since no cache card is emulated.

## 7. Consequences, plan and gates

**Consequences of today's answers**

- **GLUE.** I/O is answered as a 32-bit port where the GLUE gives 8 bits, so a word or long access to a device takes one charged cycle instead of two or four. Moira would burst-fill on IBE/DBE, which the board cannot; this is unreached with the ROM's and System 7.0's CACR values.
- **IIci, IIsi, IIfx, Duo.** RAM (and the IIfx ROM) are answered as 16-bit ports where the board gives STERM and a burst:
  - a long is split in two;
  - every instruction miss pays +4;
  - with CACR $3919 the real line burst never happens, so the hit rate is too low and timing too slow;
  - their 8-bit I/O is answered as 16 bits.
- **V8.** RAM at 16 bits is right; the 32-bit ROM pays the narrow-port charge.
- **PowerBook 140/170.** 32-bit RAM is answered as 16 bits.
- **Fault frames.** Patches 0003 and 0009 (`extern/moira/patches/queue.tsv`: the second word and the faulted size of a split long word) act today on every board answered 16 bits, most of them really 32-bit. Their real 16-bit case is LC II/Classic II RAM and the Classic II FPU/ROM slot. The capture they wait for can be taken on the slot (a card that asserts /BERR on the second cycle).

**Recommended shape**

- **CPU behaviour goes to the Moira patch queue**, upstream style:
  - `/CDIS`: a level input, `setCDIS(bool)` like the IPL setter. `refresh()` becomes `active = emulated && enable && !cdis`, with no flush.
  - Termination: keep `dsack()` for width, and add a delegate for STERM and the burst acknowledge. `burstEnabled()` then requires STERM, CBACK and IBE/DBE; the default keeps today's behaviour.
  - Charge three clocks for a DSACK cycle, two for STERM, one per further burst long word.
- **Each board answers for itself** ("one concern per owner"):
  - every `*Memory` returns its region's width, termination and burst capability, and the wrapper's `dsack()` only forwards;
  - `MacIIMemory`, owner of VIA2, raises /CDIS when DDRB bit 0 is 1 and ORB bit 0 is 0 (done 2026-12-03);
  - no other board has a CDIS wire to model.

**Gates in place (2026-12-03)**

- `icache020_test` § `checkCiin030` (asset-none, the core): with CIIN
  asserted over a range, a 68030 instruction or data miss there is not
  filled, an entry already present is still served, and an aligned
  long-word write under WA = 1 still allocates (CIIN is ignored on writes)
  — UM030 § 5.7.1, p. 299; § 6.1, p. 307; § 6.1.2.1, p. 310. Dirk's
  `Cache.cpp` agrees on all three; no known-list entry.
- `ciin_board_test` (asset-none, the boards): every 68030 profile of the
  catalogue answers CIIN negated at every 1 MB of the physical space and
  at its named RAM, ROM, I/O, slot and video addresses; a 68030 board
  class without a `ciin()` does not compile.
- `<profile>_cimap_etalon` (31 profiles, the board's own PRAM mode) and
  `<profile>_cimap24/32_etalon` (23 forced legs): the table of § 4.3
  pinned per profile and mode, the I/O invariant whenever CACR.ED was seen
  set over 120 Finder frames, and a coherence read: VIA1 T1C-L read twice
  through Moira's `DCache::read` (then the bus when the cache declines),
  1/8 frame apart, gives two values and is never served from the cache.
- `icache020_test` § `checkTransparentCi030` (asset-none, the core,
  upstream PR #65 and queue patch 18): with TC.E clear, a matching TT register with
  CI keeps two data reads out of the cache (two bus reads) and one without
  CI lets the second hit (UM030 § 9.7.3, p. 477; § 9.7.2, p. 476); with
  both registers matching, the access is inhibited if either has CI, in
  either order, TC.E set or clear (§ 9.3, p. 447). Before those patches the
  core ignored the TT registers while TC.E was clear and took the first
  matching register's CI; the cimap probe, which reads them as the manual
  does, failed such a state, and no measured machine reaches one. It now
  reads them as the core does.

- `icache020_test` § `checkCdis` (asset-none, the core): 68020, 68EC020
  and 68030 — with the pin asserted and the CACR enabled an instruction
  (and, on the 68030, a data) access neither hits nor fills, as with the
  enable bit cleared; entries filled before it are served again, with no
  bus cycle, once it is negated; the CACR reads back unchanged; the pin is
  negated at power-up, kept across `reset()` and restored by a state load.
- `glue_cdis_test` (asset-none, the boards): on the II, II FDHD, IIx, IIcx
  and SE/30, VIA2 DDRB/ORB writes through the bus assert and negate the
  pin, PB0 as an input leaves it negated, the ROM's VIA2 initialisation and
  a board reset negate it, a save state restores it, and when the CPU
  chunk's pin byte contradicts the restored VIA2 the pin follows VIA2 in
  both restore orders; `setCDIS()` has one caller, `MacIIMemory.cpp`.

- `icache020_test` § `checkTermination030` (asset-none, the core, queue
  patch 17): on a 32-bit port a 68030 data or instruction miss with
  DBE/IBE bursts the whole line for the default answer and `STERM | CBACK`,
  and fills one long word for 0, `STERM` alone and `CBACK` alone; a 16-bit
  port never bursts and is never asked; 8 x NOP + DBF with the cache off
  costs 32 clocks a pass (37 for 0 and `CBACK` alone on the 68030, 32 on
  the 68020 whatever the answer), 22 with every fetch a hit, 52 from a
  16-bit port, and `sterm()` is never asked on a hit. The default answer
  reproduces the previous counts.
- `bus_port_board_test` (asset-none, the boards): each relayed memory
  class against `tests/bus_port_board.tsv` (both bounds, the middle and
  every 16 MB of each region), every profile with RAM, ROM and I/O rows;
  the rows where the model differs from the hardware are printed.

**Gates still planned**

- `tools/dirk_moira` replay of the oracle vectors on the queue with patch 17.

**Expected blast radius**

- /CDIS: none, since no ROM drives it.
- Termination, at each board's switch (none moved on 2026-12-03, every answer being the previous one): the boot etalons of the IIci, IIsi, IIfx, Duo, PowerBook 140, LC II and Classic II, and the timing-sensitive gates (`lcii_asc_chime_etalon`, `cclassic_asc_chime_etalon`, `iifx_input_etalon`, `duo230_sleep_etalon`, `lcii_simcity_etalon`, agent frame budgets). Settled-screen pixel pins should hold.

## 8. Open [F] items and what settles each

1. **/CDIS level on the IIcx and SE/30** while PB0 is an input, with no pull-up drawn — settled by the 65C22 data sheet's port-B input pull-up, or a meter on a real board.
2. **/CDIS latency, and write hits while disabled** — a capture on a 68030.
3. **CDIS wiring on the IIsi, IIfx, Sonora, VASP, Niagra, Pangola, Mac TV and the production Duo**, and the PB6 of "Tim" — those boards' schematics or Developer Notes.
4. **V8 DSACK code per region** (ROM 32-bit is inferred from wiring; I/O) — the V8 ERS or a bus capture on an LC II.
5. **ROM termination on the IIci and IIsi; NuBus width and termination** through the NuChip/BIU — schematics or a bus capture.
6. **Color Classic, Mac TV, Sonora, VASP, Niagra and Pangola widths**, and whether the production Duo MSC bursts — their schematics.
7. ~~The 68020 /CDIS semantics~~ — settled on 2026-12-03 by MC68020UM-1992 § 3.10 and § 4.3 (§ 3).
8. **The MMU CI ranges each ROM maps** — settled for the 31 profiles and the modes measured in § 4.3 (as built in POM68K, [C]). Open: the template data itself (decoded from each ROM), the modes not measured (GLUE 32-bit, Duo 32-bit, PowerBook 150 24-bit), and System versions other than the etalons' own.
9. **The CACR each System version writes** on each 030 board — a `didChangeCACR` trace per System.
10. **Patches 0003 and 0009** — a capture on a real 16-bit port.
