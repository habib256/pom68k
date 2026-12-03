Title: 68030: a burst fill needs STERM and CBACK

Body:

A 32-bit port of a 68030 system terminates a bus cycle either asynchronously with DSACK0/DSACK1 or synchronously with STERM, and only a synchronous port that also acknowledges the burst request can fill a cache line in burst mode. Moira asks the host for the port width only (`dsack()`), and `burstEnabled()` (Cache.cpp) lets every 32-bit port burst. Real boards differ exactly there. Three 68030 Macintosh boards as examples: the SE/30 has 32-bit RAM terminated by DSACK, with STERM and CBACK pulled up, so it never bursts; on the IIci, the memory controller drives STERM and CBACK, so the RAM bursts; the PowerBook 170 has 32-bit DSACK RAM. A host for such a board cannot express the difference today.

What the manual says (MC68030UM, second edition):

- §6.1.3.2: "To operate in the burst mode, the device or external hardware must be able to increment the low order address bits if required, and the current cycle must be a 32-bit synchronous transfer (STERM must be asserted) as described in SECTION 7 BUS OPERATION. The device must also assert CBACK (at the same time as STERM) at the end of the cycle in which the MC68030 asserts CBREQ."
- §6.1.3.2: "If the responding device does not support the burst mode and it terminates cycles with STERM, it should not acknowledge the request with the assertion of the cache burst acknowledge (CBACK) signal. The MC68030 ignores the assertion of CBACK during cycles terminated with DSACKx." §7.2.8 says it again: "During any bus cycle terminated by DSACKx or BERR, the assertion of CBACK is completely ignored."
- §7.3.7: "The MC68030 allows burst filling only from 32-bit ports that terminate bus cycles with the synchronous termination signal (STERM) and respond to CBREQ by asserting the cache burst acknowledge signal (CBACK)."
- §6.1.3.1: "When a cachable access is initiated and a burst mode operation is not requested by the MC68030 or is not supported by external hardware, the bus controller transfers a single long word for the corresponding cache entry."

The minimum length of a cycle depends on the termination, too:

- §7.2.8: "Although the processor can transfer data in a minimum of three clock cycles when the cycle is terminated with DSACKx, the processor inserts wait cycles in clock period increments until DSACKx is recognized." §7.2.9 repeats it for DSACK cycles that run synchronously to the clock: "the minimum cycle time for these cycles is also three clocks."
- §7.2.10: STERM "can be asserted (and data can be transferred) earlier than for a cycle terminated with DSACKx causing the processor to perform a minimum access time transfer in two clock periods."
- §11.3.3: "All bus cycles are assumed to take two clock periods" (the same in §11.3.1 for the cache case).

The change:

- A new delegate `u8 sterm(u32 addr) const` returns the flags `STERM` and `CBACK` of the addressed device: 0 for a device that terminates with DSACK, `STERM` for a synchronous device without bursts, `STERM | CBACK` for a synchronous device that supports bursts. The two flags are declared next to the DSACK constants in MoiraTypes.h.
- `Cache::burstAcknowledged()` replaces the port-width test in `ICache::burstEnabled()` and `DCache::burstEnabled()`: a miss with IBE or DBE set is filled in burst mode only if `dsack()` reports a 32-bit port and `sterm()` reports both flags. Otherwise, the cache loads a single long word. CBACK without STERM doesn't burst.
- `readInstr()` charges a 68030 instruction fill from a 32-bit port one clock more if the device terminates with DSACK. The fill charge of two clocks matches the two-clock bus cycle of §11.3.3, which is the STERM minimum, and a DSACK cycle takes at least three. The narrow-port charge (+4) is unchanged. A 16-bit fill is two DSACK cycles, at least six clocks, which is what 2 + 4 already gives.
- The default implementation returns `STERM | CBACK` for a 32-bit port and 0 otherwise. A host that doesn't implement `sterm()` keeps the current behaviour: every 32-bit port bursts and every fill is charged as before. The Musashi facade defines it the same way (it is built with `MOIRA_VIRTUAL_API=false`).
- The CPU calls `sterm()` only on a 68030 cache miss from a 32-bit port: in `burstEnabled()` (after the CACR test) and for an instruction fill. It is not called on a cache hit, on a narrower port, on the 68020 (it has no STERM input) or on the 68040 (its bus has no dynamic sizing and its caches aren't emulated). No state is added, so snapshots are unaffected.

Not changed, on purpose:

- The long words that follow the first one in a burst are not charged, as today. The manual gives them at least one clock each on the bus ("the second, third, and fourth cycles latch data on successive falling edges of the clock at a minimum", §7.2.10), but the first long word goes to the execution unit at once: "when data from the first cycle is returned, it is immediately available for the execution unit (EU). However, data from the burst fill cycles is not available to the EU until the burst operation is complete" (§6.1.3.2). Whether the execution unit waits for the burst depends on what it does next, and Moira doesn't charge bus time that the execution unit doesn't wait for (data cycles aren't charged either). This keeps the default timing unchanged, too.
- Data cycles: no charge, as before.
- A device can end a burst early by negating CBACK, or assert CIIN or BERR on cycles 2 to 4 (§6.1.3.2, §7.3.7). The address bus is held constant during a burst ("The MC68030 holds the entire address bus constant for the duration of the burst cycle", §6.1.3.2), so the device decides from the first address. `sterm()` answers for the whole line, as today.

Tests (in `MmuExecTests.cpp`, new test case "Bus termination (68030)", next to the instruction cache tests; `TestCPU` gets a `portSterm` answer, -1 selecting the default, and a call counter):

- The default answer is `STERM | CBACK` for a 32-bit port and 0 for 16- and 8-bit ports.
- Data cache, 32-bit port, DBE set, `MOVE.L` from the third long word of a line: the default and `STERM | CBACK` read the whole line in wrap-around order (4 long words), and the next long word is a hit. 0, `STERM` alone and `CBACK` alone read one long word, and the next long word misses.
- A 16-bit port answering `STERM | CBACK` doesn't burst, and `sterm()` isn't called.
- Instruction cache, IBE set, a jump to the start of a line: 4 long word reads for the default and `STERM | CBACK`, 1 for the other three answers.
- Timing, with the loop of "Instruction cache hits keep the 68020 table timing" (five fills per iteration with the cache disabled): on the 68030, the answers 0 and `CBACK` take one clock more per fill (100 × 37 instead of 100 × 32 clocks); the default, `STERM` and `STERM | CBACK` take the current time. With the cache enabled (all hits), every answer takes the current time and `sterm()` isn't called. On the 68020, every answer takes the current time and `sterm()` isn't called.
- On the 68040, the answers 0 and the default take the same time, and `sterm()` isn't called.

No existing expectation changed. Mutation check: each of these makes the new test case fail, the rest of the suite passing: ignoring `sterm()` in `burstAcknowledged()` (9 assertions), testing `STERM` only (3) or `CBACK` only (3), dropping the extra clock (2), charging it on the 68020 too (7), calling `sterm()` on every bus fetch (8). A default that returns 0 fails 8 assertions in 3 test cases, among them the existing burst checks of "Data Cache". Dropping the `fill` condition from the extra clock is not detected: with the instruction cache emulated, `fill` equals `busAccess`, so the condition only matters with `MOIRA_EMULATE_ICACHE` disabled, where the new test case is skipped.

What was run: `ctest -LE dasm` passes on this commit (25/25), including Unit (186 test cases, 6570 assertions), RetryMoira030 and RetryMoira040.

Not covered:

- No hardware capture. The evidence is the manual; the board examples are from Apple's schematics and the *Guide to the Macintosh Family Hardware*.
- Wait states are not modelled, as before: `sterm()` gives the termination, not the length of a particular board's cycles.
- A bus error on a burst cycle after the first one "does not take an exception" (§6.1.3.2); `burstFill()` lets the exception of `read32()` escape today. The first access of an operand that crosses a line boundary is not burst-filled (§6.1.3.2); Moira bursts it. Both are separate changes.
